package main

import (
	"bufio"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/platform"
)

// installScope is set at link time (-X main.installScope=machine) for the
// per-machine installer; any other value keeps the per-user layout.
var installScope string

func machineScope() bool { return installScope == "machine" }

// Exit codes of scripts/release/zan-installer.nsi, which the machine scope
// replaces: zan-updater's machine-apply hands them back unchanged, and
// scripts/release/test-win-machine-installer.ps1 asserts them for both.
const (
	rcBrowserRunning = 3
	rcInstallerBusy  = 4
	rcNotAdmin       = 5
	rcHardenFailed   = 10
	rcCustomDir      = 11
	rcReparse        = 12
	rcUnsafeACL      = 13
	rcNotOwned       = 14
	rcStageFailed    = 15
	rcMarkerFailed   = 16
	// rcConflict is new with this installer: the root holds an unfinished
	// activation this Setup must not overwrite (machine-apply refuses the same).
	rcConflict = platform.MachineConflictExitCode
)

const (
	machineAppDir        = platform.MachineAppDirName
	machineAppOld        = platform.MachineOldDirName
	machineAppStaging    = platform.MachineStagingDirName
	machineStagingMarker = platform.MachineStagingMarkerFile
	machineLayoutLine    = platform.MachineLayoutMarkerLine
)

type exitError struct {
	code int
	err  error
}

func (e *exitError) Error() string { return e.err.Error() }
func (e *exitError) Unwrap() error { return e.err }

func failf(code int, format string, args ...any) error {
	return &exitError{code: code, err: fmt.Errorf(format, args...)}
}

func exitCodeOf(err error) int {
	var ee *exitError
	if errors.As(err, &ee) {
		return ee.code
	}
	return 1
}

// commandLineTail is the raw command line after argv[0], passed on verbatim
// so the elevated copy parses /D= and _?= exactly as this one did.
func commandLineTail(raw string) string {
	raw = strings.TrimLeft(raw, " \t")
	if strings.HasPrefix(raw, `"`) {
		if end := strings.Index(raw[1:], `"`); end >= 0 {
			return strings.TrimLeft(raw[end+2:], " \t")
		}
		return ""
	}
	if i := strings.IndexAny(raw, " \t"); i >= 0 {
		return strings.TrimLeft(raw[i:], " \t")
	}
	return ""
}

// machineHost is what the machine layout needs from Windows; tests fake it.
type machineHost interface {
	// inspect returns whether path exists, or an exitError with rcReparse or
	// rcUnsafeACL when it is a reparse point, the wrong type or badly secured.
	inspect(path string, wantDir bool) (bool, error)
	// locked reports whether an existing file cannot be opened exclusively.
	locked(path string) bool
	grantAppContainer(dir string) error
	register(root, version string, desktop bool) error
	unregister(root string) error
}

// machineLayout is zan-installer.nsi in Go: the fixed <ProgramFiles>\Zan root
// with the committed tree in Application\ and the launcher, updater, icon,
// uninstaller and text markers beside it.
type machineLayout struct {
	pf   string
	root string
	host machineHost
	// writeFile and rename are the only writes of an activation; tests make them fail.
	writeFile func(dst string, src io.Reader) error
	rename    func(oldPath, newPath string) error
	remove    func(path string) error
}

func newMachineLayout(pf string, host machineHost) machineLayout {
	return machineLayout{pf: pf, root: filepath.Join(pf, "Zan"), host: host, writeFile: writeFileSynced, rename: os.Rename, remove: os.Remove}
}

// machineRootFiles are replaced through name.new (written and synced before
// anything live changes) and name.old (the previous file, kept for rollback).
var machineRootFiles = []string{"ZanLauncher.exe", "zan-updater.exe", "zan.ico", installer.UninstallerName, installer.MarkerFile}

func markerText(version string) string {
	return "zan=" + version + "\r\n" + machineLayoutLine + "\r\n"
}

func (m machineLayout) path(rel string) string { return filepath.Join(m.root, rel) }

// checkFixedDir is AssertFixedInstallDir for /D=, --dir and _?=.
func (m machineLayout) checkFixedDir(dir string) error {
	if dir != "" && !strings.EqualFold(filepath.Clean(dir), m.root) {
		return failf(rcCustomDir, "custom install directories are not supported: Zan must be installed to %s (got %s)", m.root, dir)
	}
	return nil
}

// checkTree is AssertProtectedTree; it reports whether the root exists.
func (m machineLayout) checkTree() (bool, error) {
	if ok, err := m.host.inspect(m.pf, true); err != nil {
		return false, err
	} else if !ok {
		return false, failf(rcReparse, "%s does not exist", m.pf)
	}
	rootExists, err := m.host.inspect(m.root, true)
	if err != nil {
		return false, err
	}
	dirs := []string{machineAppDir, machineAppOld, machineAppStaging}
	if rootExists {
		dirs = append(dirs, m.backups(machineAppDir)...)
	}
	for _, d := range dirs {
		if _, err := m.host.inspect(m.path(d), true); err != nil {
			return false, err
		}
	}
	if !rootExists {
		return false, nil
	}
	files := []string{
		installer.MarkerFile + ".tmp", machineStagingMarker, machineStagingMarker + ".tmp",
		filepath.Join(machineAppDir, "chrome.exe"), filepath.Join(machineAppDir, "zan-version.json"),
		filepath.Join(machineAppDir, "ZanLauncher.exe"), filepath.Join(machineAppDir, "zan-updater.exe"),
	}
	for _, name := range machineRootFiles {
		files = append(files, name, name+".new")
		files = append(files, m.backups(name)...)
	}
	for _, f := range files {
		if _, err := m.host.inspect(m.path(f), false); err != nil {
			return false, err
		}
	}
	return true, nil
}

// backups lists the existing backup slots of name in the root: name.old (the
// one zan-installer.nsi knows), then name.old1, name.old2, ...
func (m machineLayout) backups(name string) []string {
	entries, err := os.ReadDir(m.root)
	if err != nil {
		return nil
	}
	var out []string
	for _, e := range entries {
		rest, ok := strings.CutPrefix(e.Name(), name+".old")
		if ok && strings.Trim(rest, "0123456789") == "" {
			out = append(out, e.Name())
		}
	}
	return out
}

// freeBackup is the first backup slot of name that does not exist yet.
func (m machineLayout) freeBackup(name string) (string, error) {
	for i := 0; i < 100; i++ {
		slot := name + ".old"
		if i > 0 {
			slot += strconv.Itoa(i)
		}
		if _, err := os.Lstat(m.path(slot)); errors.Is(err, os.ErrNotExist) {
			return slot, nil
		}
	}
	return "", fmt.Errorf("no free backup slot for %s: remove the %s.old* left by earlier runs", name, name)
}

// hasMachineMarker is HasMachineMarkerFile: a regular file with the layout line.
func hasMachineMarker(path string) bool {
	st, err := os.Lstat(path)
	if err != nil || !st.Mode().IsRegular() {
		return false
	}
	f, err := os.Open(path)
	if err != nil {
		return false
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		if strings.TrimRight(sc.Text(), "\r") == machineLayoutLine {
			return true
		}
	}
	return false
}

func (m machineLayout) checkOwned() error {
	if hasMachineMarker(m.path(installer.MarkerFile)) || hasMachineMarker(m.path(machineStagingMarker)) {
		return nil
	}
	entries, err := os.ReadDir(m.root)
	if err != nil {
		return failf(rcNotOwned, "read %s: %v", m.root, err)
	}
	for _, e := range entries {
		if e.Name() != machineStagingMarker+".tmp" {
			return failf(rcNotOwned, "target directory %s is not empty and does not belong to Zan", m.root)
		}
	}
	return nil
}

// writeStagingMarker commits .zan-staging through .zan-staging.tmp so a reader
// sees all of it or none. Beside the lines zan-installer.nsi writes it names
// the installer by its SHA-256, which machine-apply matches to its candidate.
func (m machineLayout) writeStagingMarker(version, sha string) error {
	name := machineStagingMarker
	tmp := m.path(name + ".tmp")
	f, err := os.Create(tmp)
	if err == nil {
		_, err = io.WriteString(f, markerText(version)+"sha256="+sha+"\r\n")
		if err == nil {
			err = f.Sync()
		}
		if cerr := f.Close(); err == nil {
			err = cerr
		}
	}
	if err == nil {
		err = os.Rename(tmp, m.path(name))
	}
	if err != nil {
		return failf(rcMarkerFailed, "write %s: %v", name, err)
	}
	return nil
}

// checkCandidate decides, under the installer mutex, whether this Setup may lay
// version over the root. A /S run takes the rows machine-apply takes
// (platform.ClassifyMachineApply): it never replaces a newer committed or
// half-installed version, a tree of its version nobody claims, or another
// installer's half install of it; the same version finished is reinstalled.
// Run interactively, a person may replace a committed version of any number,
// as with zan-installer.nsi, but not an unfinished newer one or another
// installer's half install of this version.
func (m machineLayout) checkCandidate(version, sha string, silent bool) error {
	st := platform.ReadMachineInstallState(m.root)
	if silent {
		if action, row, err := platform.ClassifyMachineApply(st, version, sha, ""); action == platform.MachineApplyRefuse {
			return failf(rcConflict, "refusing to install Zan %s over this installation (%s): %v", version, row, err)
		}
		return nil
	}
	if st.Committed != "" && st.Complete(st.Committed) {
		return nil
	}
	if st.Staging && st.StagingVersion != "" {
		if c, err := manifest.CompareSemver(st.StagingVersion, version); err == nil {
			if c > 0 {
				return failf(rcConflict, "%s holds an unfinished Zan %s, newer than this Setup (%s); run Zan Setup %s to finish it", machineStagingMarker, st.StagingVersion, version, st.StagingVersion)
			}
			if c == 0 && st.StagingSHA256 != "" && !strings.EqualFold(st.StagingSHA256, sha) {
				return failf(rcConflict, "%s holds an unfinished Zan %s from a different Setup (sha256 %s)", machineStagingMarker, version, st.StagingSHA256)
			}
		}
	}
	if st.Tree != "" {
		if c, err := manifest.CompareSemver(st.Tree, version); err == nil && c > 0 {
			return failf(rcConflict, "%s holds an unfinished Zan %s, newer than this Setup (%s); run Zan Setup %s to finish it", machineAppDir, st.Tree, version, st.Tree)
		}
	}
	if st.Committed != "" {
		if c, err := manifest.CompareSemver(st.Committed, version); err == nil && c > 0 {
			return failf(rcConflict, "%s holds an unfinished Zan %s, newer than this Setup (%s); run Zan Setup %s to finish it", installer.MarkerFile, st.Committed, version, st.Committed)
		}
	}
	return nil
}

func fileSHA256(path string) (string, error) {
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return "", err
	}
	return hex.EncodeToString(h.Sum(nil)), nil
}

func (m machineLayout) checkNotRunning() error {
	for _, f := range []string{"chrome.exe", "chrome.dll", "zan_invar_shell.dll"} {
		p := filepath.Join(m.root, machineAppDir, f)
		if m.host.locked(p) {
			return failf(rcBrowserRunning, "Zan is currently running (%s is in use); close all Zan windows and try again", p)
		}
	}
	return nil
}

func pathExists(p string) bool {
	_, err := os.Lstat(p)
	return err == nil
}

// removeTree removes dir and confirms it is gone.
func removeTree(dir string) error {
	if err := os.RemoveAll(dir); err != nil {
		return err
	}
	if _, err := os.Lstat(dir); !errors.Is(err, os.ErrNotExist) {
		return fmt.Errorf("%s still exists", dir)
	}
	return nil
}

func removeFile(p string) error {
	if err := os.Remove(p); err != nil && !errors.Is(err, os.ErrNotExist) {
		return err
	}
	return nil
}

// writeFileSynced writes all of src to dst and flushes it to disk; a partial dst is removed.
func writeFileSynced(dst string, src io.Reader) error {
	out, err := os.Create(dst)
	if err != nil {
		return err
	}
	_, err = io.Copy(out, src)
	if err == nil {
		err = out.Sync()
	}
	if cerr := out.Close(); err == nil {
		err = cerr
	}
	if err != nil {
		_ = os.Remove(dst)
	}
	return err
}

// prepareRootFile writes root/name.new from src.
func (m machineLayout) prepareRootFile(name string, src func() (io.Reader, func(), error)) error {
	r, done, err := src()
	if err != nil {
		return err
	}
	defer done()
	return m.writeFile(m.path(name+".new"), r)
}

func fromFile(path string) func() (io.Reader, func(), error) {
	return func() (io.Reader, func(), error) {
		f, err := os.Open(path)
		if err != nil {
			return nil, nil, err
		}
		return f, func() { _ = f.Close() }, nil
	}
}

// fromPrefix is the first n bytes of path: an unsigned installer's stub.
func fromPrefix(path string, n int64) func() (io.Reader, func(), error) {
	return func() (io.Reader, func(), error) {
		f, err := os.Open(path)
		if err != nil {
			return nil, nil, err
		}
		return io.NewSectionReader(f, 0, n), func() { _ = f.Close() }, nil
	}
}

type machineInstallOptions struct {
	// silent is a /S run (zan-updater's machine-apply, or unattended by hand).
	silent   bool
	desktop  bool
	progress func(pct int, stage, detail string)
	cancel   <-chan struct{}
}

// install is the Install section of zan-installer.nsi.
func (m machineLayout) install(exePath string, tr installer.Trailer, o machineInstallOptions) error {
	progress := o.progress
	if progress == nil {
		progress = func(int, string, string) {}
	}
	if err := installer.ValidateVersion(tr.Version); err != nil {
		return failf(rcStageFailed, "%v", err)
	}
	rootExists, err := m.checkTree()
	if err != nil {
		return err
	}
	if rootExists {
		if err := m.checkOwned(); err != nil {
			return err
		}
	}
	if err := os.MkdirAll(m.root, 0o755); err != nil {
		return failf(rcStageFailed, "create %s: %v", m.root, err)
	}
	ownSHA, err := fileSHA256(exePath)
	if err != nil {
		return failf(rcStageFailed, "hash %s: %v", exePath, err)
	}
	if err := m.checkCandidate(tr.Version, ownSHA, o.silent); err != nil {
		return err
	}
	// Refused before .zan-staging is written: a run turned away for a running
	// browser leaves no staging that a later Setup would read as a half install.
	if err := m.checkNotRunning(); err != nil {
		return err
	}
	// .zan-staging marks the root before anything is unpacked, so an interrupted
	// first install is still recognized as Zan's. Until the activation starts,
	// every way out puts back the marker that was there (or none).
	app, staging := m.path(machineAppDir), m.path(machineAppStaging)
	prevMarker, prevMarkerErr := os.ReadFile(m.path(machineStagingMarker))
	if err := m.writeStagingMarker(tr.Version, ownSHA); err != nil {
		return err
	}
	abandon := func(err error) error {
		_ = os.RemoveAll(staging)
		if prevMarkerErr == nil {
			_ = os.WriteFile(m.path(machineStagingMarker), prevMarker, 0o644)
		} else {
			_ = os.Remove(m.path(machineStagingMarker))
		}
		return err
	}
	if err := removeTree(staging); err != nil {
		return abandon(failf(rcStageFailed, "failed to stage Zan %s (existing installation preserved): %v", tr.Version, err))
	}
	// Nothing live and no backup is removed or moved until everything this run
	// installs has been written and synced: Application.staging and the root
	// <name>.new files. Then the activation only renames, each live item into a
	// backup slot nobody uses yet (never over an earlier backup, which may be the
	// last committed copy after an interrupted run), and is undone in reverse on
	// any failure. Backups are dropped only after the commit, and never promoted.
	stageFail := func(format string, args ...any) error {
		return abandon(failf(rcStageFailed, "failed to stage Zan %s (existing installation preserved): %s", tr.Version, fmt.Sprintf(format, args...)))
	}
	progress(10, "Unpacking Zan engine", "Verifying payload")
	err = installer.ExtractPayloadWithCancel(exePath, tr, staging, func(stage string, pct int) {
		progress(10+pct*70/100, "Unpacking Zan engine", stage)
	}, o.cancel)
	if errors.Is(err, installer.ErrInstallCancelled) {
		return abandon(err)
	}
	if err != nil {
		return stageFail("%v", err)
	}
	for _, req := range []string{"chrome.exe", "zan-version.json", "ZanLauncher.exe", "zan-updater.exe"} {
		if st, err := os.Lstat(filepath.Join(staging, req)); err != nil || !st.Mode().IsRegular() {
			return stageFail("payload missing %s", req)
		}
	}
	bv, err := platform.ReadBundleVersion(filepath.Join(staging, "zan-version.json"))
	if err != nil {
		return stageFail("payload zan-version.json invalid: %v", err)
	}
	if c, err := manifest.CompareSemver(bv.Version, tr.Version); err != nil || c != 0 {
		return stageFail("payload zan-version.json version %q does not match installer version %q", bv.Version, tr.Version)
	}
	ownUninstaller, err := installer.PayloadUninstaller(exePath, tr, staging)
	if err != nil {
		return stageFail("%v", err)
	}
	progress(84, "Configuring Windows sandbox", "Applying AppContainer RX permissions")
	if err := m.host.grantAppContainer(staging); err != nil {
		return stageFail("%v", err)
	}
	if o.cancel != nil {
		select {
		case <-o.cancel:
			return abandon(installer.ErrInstallCancelled)
		default:
		}
	}
	if err := m.checkNotRunning(); err != nil {
		return abandon(err)
	}

	// Everything the activation installs is written and synced beside the live
	// files first; from here on the activation is renames only, each undone in
	// reverse order if a later step fails, so a full disk or a refused rename
	// leaves the previous version complete.
	progress(86, "Activating Zan "+tr.Version, "Preparing launcher, updater and uninstaller")
	type rootItem struct {
		name string
		src  func() (io.Reader, func(), error)
	}
	items := []rootItem{
		{"ZanLauncher.exe", fromFile(filepath.Join(staging, "ZanLauncher.exe"))},
		{"zan-updater.exe", fromFile(filepath.Join(staging, "zan-updater.exe"))},
	}
	if ico := filepath.Join(staging, "zan.ico"); pathExists(ico) {
		items = append(items, rootItem{"zan.ico", fromFile(ico)})
	}
	if ownUninstaller {
		items = append(items, rootItem{installer.UninstallerName, fromFile(filepath.Join(staging, installer.UninstallerName))})
	} else {
		items = append(items, rootItem{installer.UninstallerName, fromPrefix(exePath, int64(tr.UIOffset))})
	}
	marker := markerText(tr.Version)
	items = append(items, rootItem{installer.MarkerFile, func() (io.Reader, func(), error) {
		return strings.NewReader(marker), func() {}, nil
	}})
	discardPrepared := func() {
		for _, name := range machineRootFiles {
			_ = os.Remove(m.path(name + ".new"))
		}
	}
	for _, it := range items {
		if err := m.prepareRootFile(it.name, it.src); err != nil {
			discardPrepared()
			return stageFail("prepare %s: %v", it.name, err)
		}
	}

	progress(88, "Activating Zan "+tr.Version, "Swapping application tree")
	var undo []func() error
	activateFail := func(format string, args ...any) error {
		cause := fmt.Sprintf(format, args...)
		var undoErrs []string
		for i := len(undo) - 1; i >= 0; i-- {
			if err := undo[i](); err != nil {
				undoErrs = append(undoErrs, err.Error())
			}
		}
		if len(undoErrs) > 0 {
			// Nothing more is removed: what is left is what a repair needs.
			return failf(rcStageFailed, "Zan %s could not be activated (%s) and rolling back failed (%s): Zan needs repair; free those files and run Zan Setup again (the %s.old* and *.old* backups hold the previous version)",
				tr.Version, cause, strings.Join(undoErrs, "; "), machineAppDir)
		}
		discardPrepared()
		return stageFail("%s", cause)
	}
	// rotate moves a live item into its first free backup slot.
	rotate := func(name string) error {
		slot, err := m.freeBackup(name)
		if err == nil {
			err = m.rename(m.path(name), m.path(slot))
		}
		if err != nil {
			return activateFail("rotate %s: %v", name, err)
		}
		undo = append(undo, func() error { return m.rename(m.path(slot), m.path(name)) })
		return nil
	}
	if pathExists(app) {
		if err := rotate(machineAppDir); err != nil {
			return err
		}
	}
	if err := m.rename(staging, app); err != nil {
		return activateFail("activate %s: %v", machineAppDir, err)
	}
	undo = append(undo, func() error { return m.rename(app, staging) })
	for _, it := range items {
		dst := m.path(it.name)
		if pathExists(dst) {
			if err := rotate(it.name); err != nil {
				return err
			}
		}
		if err := m.rename(dst+".new", dst); err != nil {
			return activateFail("install %s: %v", it.name, err)
		}
		undo = append(undo, func() error { return m.remove(dst) })
	}

	progress(94, "Registering Windows integration", "Shortcuts & HKLM registration")
	if err := m.host.register(m.root, tr.Version, o.desktop); err != nil {
		return activateFail("register Windows integration: %v", err)
	}
	if ownUninstaller {
		_ = os.Remove(filepath.Join(app, installer.UninstallerName))
	}
	for _, slot := range m.backups(machineAppDir) {
		_ = os.RemoveAll(m.path(slot))
	}
	for _, name := range machineRootFiles {
		for _, slot := range m.backups(name) {
			_ = os.Remove(m.path(slot))
		}
	}
	if err := m.remove(m.path(machineStagingMarker)); err != nil && !errors.Is(err, os.ErrNotExist) {
		return failf(rcMarkerFailed, "remove %s: %v", machineStagingMarker, err)
	}
	_ = os.Remove(m.path(machineStagingMarker + ".tmp"))
	return nil
}

// uninstall is the Uninstall section of zan-installer.nsi: payload first, then
// shortcuts, registry and markers, so a locked file leaves the retry entry.
// Uninstall.exe itself is left to the caller, which is usually running it.
func (m machineLayout) uninstall() error {
	rootExists, err := m.checkTree()
	if err != nil {
		return err
	}
	if !rootExists {
		return failf(rcNotOwned, "refusing to uninstall: %s does not exist", m.root)
	}
	if !hasMachineMarker(m.path(installer.MarkerFile)) {
		return failf(rcNotOwned, "refusing to uninstall: %s is missing a valid %s", m.root, installer.MarkerFile)
	}
	if err := m.checkNotRunning(); err != nil {
		return err
	}
	busy := func(err error) error {
		return failf(rcStageFailed, "unable to remove Zan files (a file in %s is in use); close all programs using Zan and retry: %v", m.root, err)
	}
	for _, d := range append([]string{machineAppDir, machineAppOld, machineAppStaging}, m.backups(machineAppDir)...) {
		if err := removeTree(m.path(d)); err != nil {
			return busy(err)
		}
	}
	payload := append([]string{installer.UninstallerName + ".new"}, m.backups(installer.UninstallerName)...)
	for _, name := range []string{"ZanLauncher.exe", "zan-updater.exe", "zan.ico"} {
		payload = append(payload, name, name+".new")
		payload = append(payload, m.backups(name)...)
	}
	for _, f := range payload {
		if err := removeFile(m.path(f)); err != nil {
			return busy(err)
		}
	}
	if err := m.host.unregister(m.root); err != nil {
		return busy(err)
	}
	markers := append(m.backups(installer.MarkerFile), installer.MarkerFile+".new", installer.MarkerFile+".tmp",
		machineStagingMarker, machineStagingMarker+".tmp", installer.MarkerFile)
	for _, f := range markers {
		_ = os.Remove(m.path(f))
	}
	return nil
}
