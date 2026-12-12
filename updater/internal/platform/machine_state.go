package platform

import (
	"bufio"
	"bytes"
	"fmt"
	"os"
	"path/filepath"
	"strings"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/manifest"
)

// MachineInstallState is what a per-machine root says about itself, read from
// the three files the installers already keep: .zan-installed (the committed
// version), Application\zan-version.json (the tree in place) and .zan-staging
// (an activation that started, with the SHA-256 of the installer that wrote
// it when that installer records one). Intact says the programs a finished
// install runs are all there.
type MachineInstallState struct {
	Committed      string
	Tree           string
	Staging        bool
	StagingVersion string
	StagingSHA256  string
	Intact         bool
}

// machineInstallPrograms are the files a finished install needs besides its
// markers: the browser in Application, and the root launcher, updater and uninstaller.
var machineInstallPrograms = []string{
	filepath.Join(MachineAppDirName, "chrome.exe"),
	"ZanLauncher.exe",
	"zan-updater.exe",
	installer.UninstallerName,
}

func readMarkerFields(path string) (fields map[string]string, ok bool) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, false
	}
	fields = map[string]string{}
	sc := bufio.NewScanner(bytes.NewReader(bytes.TrimPrefix(raw, []byte("\xef\xbb\xbf"))))
	for sc.Scan() {
		line := strings.TrimSpace(sc.Text())
		if line == MachineLayoutMarkerLine {
			ok = true
			continue
		}
		if k, v, found := strings.Cut(line, "="); found {
			fields[k] = v
		}
	}
	return fields, ok
}

// ReadMachineInstallState reads root; a missing or malformed file reads as empty.
func ReadMachineInstallState(root string) MachineInstallState {
	var st MachineInstallState
	if f, ok := readMarkerFields(filepath.Join(root, installer.MarkerFile)); ok {
		st.Committed = f["zan"]
	}
	if f, ok := readMarkerFields(filepath.Join(root, MachineStagingMarkerFile)); ok {
		st.Staging = true
		st.StagingVersion = f["zan"]
		st.StagingSHA256 = strings.ToLower(f["sha256"])
	} else if _, err := os.Lstat(filepath.Join(root, MachineStagingMarkerFile)); err == nil {
		st.Staging = true
	}
	if bv, err := ReadBundleVersion(filepath.Join(root, MachineAppDirName, "zan-version.json")); err == nil {
		st.Tree = bv.Version
	}
	st.Intact = true
	for _, rel := range machineInstallPrograms {
		if fi, err := os.Lstat(filepath.Join(root, rel)); err != nil || !fi.Mode().IsRegular() {
			st.Intact = false
		}
	}
	return st
}

// SameVersion reports whether a and b represent the same semantic version
// (normalizing an optional leading "v").
func SameVersion(a, b string) bool {
	if a == "" || b == "" {
		return a == b
	}
	if c, err := manifest.CompareSemver(a, b); err == nil {
		return c == 0
	}
	return strings.TrimPrefix(strings.TrimSpace(a), "v") == strings.TrimPrefix(strings.TrimSpace(b), "v")
}

// Complete reports a finished activation of version: committed, in place, every
// program there, nothing pending.
func (st MachineInstallState) Complete(version string) bool {
	return version != "" && SameVersion(st.Committed, version) && SameVersion(st.Tree, version) && !st.Staging && st.Intact
}

// MachineApplyAction is what machine-apply does with a verified candidate.
type MachineApplyAction int

const (
	// MachineApplyReceipt: the candidate is already installed; record the watermark only.
	MachineApplyReceipt MachineApplyAction = iota
	// MachineApplyRunSetup: run the candidate Setup.
	MachineApplyRunSetup
	// MachineApplyRefuse: running it could overwrite a newer or different install.
	MachineApplyRefuse
)

// ClassifyMachineApply decides, for a candidate of version cand whose installer
// hashes to candSHA, what to do with the root in state st. watermark is the
// last version machine-apply recorded ("" for none, as for a Setup run by hand,
// which uses the same rows). A provable conflict wins over everything else,
// also over a program that is gone, so a damaged root never opens a way to
// overwrite a newer or a different install. The rows, in that order:
//
//   - conflict: the committed version, the tree or a staging marker above
//     cand; a staging marker of cand from a different installer (another
//     SHA-256); a tree of cand that nothing committed and no staging of this
//     installer (or of one that records no SHA, i.e. NSIS) claims: refuse.
//   - missing: no readable tree or a program gone: Setup when cand is above the
//     watermark, else refuse.
//   - receipt: committed = tree = cand, intact, no staging, cand above the
//     watermark: record, no Setup. The same already recorded is a replay: refuse.
//   - candidate: cand above the tree and the committed version: Setup.
//   - resume: tree = cand, its staging written by this installer: Setup.
func ClassifyMachineApply(st MachineInstallState, cand, candSHA, watermark string) (MachineApplyAction, string, error) {
	below := func(a, b string) bool {
		if b == "" {
			return false
		}
		c, err := manifest.CompareSemver(a, b)
		return err != nil || c < 0
	}
	sameInstaller := st.StagingSHA256 == "" || st.StagingSHA256 == strings.ToLower(candSHA)
	claimed := st.Staging && SameVersion(st.StagingVersion, cand) && sameInstaller
	conflict := func(why string) (MachineApplyAction, string, error) {
		return MachineApplyRefuse, "conflict", fmt.Errorf("%s (committed %q, tree %q, staging %q sha256 %q, candidate %s)",
			why, st.Committed, st.Tree, st.StagingVersion, st.StagingSHA256, cand)
	}
	switch {
	case below(cand, st.Committed):
		return conflict("a newer version is committed")
	case below(cand, st.Tree):
		return conflict("a newer tree is in place")
	case st.Staging && below(cand, st.StagingVersion):
		return conflict("a newer version is being installed")
	case st.Staging && SameVersion(st.StagingVersion, cand) && !sameInstaller:
		return conflict("another installer is installing this version")
	case SameVersion(st.Tree, cand) && !SameVersion(st.Committed, cand) && !claimed:
		return conflict("a tree of this version nothing committed or claims")
	}
	if st.Tree == "" || !st.Intact {
		if !below(cand, watermark) && !SameVersion(cand, watermark) {
			return MachineApplyRunSetup, "missing", nil
		}
		return MachineApplyRefuse, "missing", fmt.Errorf("the install is incomplete (tree %q, committed %q) and %s is not above watermark %q", st.Tree, st.Committed, cand, watermark)
	}
	if st.Complete(cand) {
		if below(cand, watermark) || SameVersion(cand, watermark) {
			return MachineApplyRefuse, "replay", fmt.Errorf("%s is installed and already recorded (watermark %q)", cand, watermark)
		}
		return MachineApplyReceipt, "receipt", nil
	}
	if !SameVersion(st.Tree, cand) && !SameVersion(st.Committed, cand) {
		return MachineApplyRunSetup, "candidate", nil
	}
	if claimed {
		return MachineApplyRunSetup, "resume", nil
	}
	return conflict("an unfinished install this candidate did not start")
}

// CheckMachineInstallComplete is the post-Setup check: version committed, in place, intact.
func CheckMachineInstallComplete(root, version string) error {
	st := ReadMachineInstallState(root)
	if !st.Complete(version) {
		return fmt.Errorf("the root holds committed %q, tree %q, staging %v, intact %v; want a finished %s", st.Committed, st.Tree, st.Staging, st.Intact, version)
	}
	if _, err := ValidateMachineAppDir(root); err != nil {
		return err
	}
	return nil
}
