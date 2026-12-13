package platform

import (
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"

	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

const (
	MachineBrowserRunningExitCode = 3
	MachineReparseExitCode        = 12
	MachineUnsafeACLExitCode      = 13
	MachineNotOwnedExitCode       = 14
	MachineStageFailedExitCode    = 15
	MachineMarkerFailedExitCode   = 16
)

type MachineExitError struct {
	Code int
	Err  error
}

func (e *MachineExitError) Error() string { return e.Err.Error() }
func (e *MachineExitError) Unwrap() error { return e.Err }
func (e *MachineExitError) ExitCode() int { return e.Code }

func machineFailf(code int, format string, args ...any) error {
	return &MachineExitError{Code: code, Err: fmt.Errorf(format, args...)}
}

func machineExitCodeOf(err error) int {
	var me *MachineExitError
	if errors.As(err, &me) && me.Code != 0 {
		return me.Code
	}
	return 1
}

type MachineDeltaRequest struct {
	InstallRoot    string
	DeltaPath      string
	TempBaseDir    string
	TargetVersion  string
	StagingSHA256  string
	FromTreeSHA256 string
	ToTreeSHA256   string
}

type machineDeltaHost interface {
	inspect(path string, wantDir bool) (bool, error)
	locked(path string) bool
	grantAppContainer(dir string) error
	updateUninstallMeta(installRoot, version string, estKB uint32) error
}

type machineDeltaActivator struct {
	root      string
	host      machineDeltaHost
	writeFile func(dst string, src io.Reader) error
	rename    func(oldPath, newPath string) error
	remove    func(path string) error
}

func newMachineDeltaActivator(root string, host machineDeltaHost) machineDeltaActivator {
	return machineDeltaActivator{
		root:      filepath.Clean(root),
		host:      host,
		writeFile: writeMachineFileSynced,
		rename:    os.Rename,
		remove:    os.Remove,
	}
}

// Root files replaced by a delta update; Uninstall.exe stays untouched so the
// signed per-machine uninstaller is preserved across delta upgrades.
var machineDeltaRootFiles = []string{"ZanLauncher.exe", "zan-updater.exe", "zan.ico", installer.MarkerFile}

func (a machineDeltaActivator) path(rel string) string { return filepath.Join(a.root, rel) }

func (a machineDeltaActivator) backups(name string) []string {
	entries, err := os.ReadDir(a.root)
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

func (a machineDeltaActivator) freeBackup(name string) (string, error) {
	for i := 0; i < 100; i++ {
		slot := name + ".old"
		if i > 0 {
			slot += strconv.Itoa(i)
		}
		if _, err := os.Lstat(a.path(slot)); errors.Is(err, os.ErrNotExist) {
			return slot, nil
		}
	}
	return "", fmt.Errorf("no free backup slot for %s", name)
}

func (a machineDeltaActivator) checkTree() error {
	parent := filepath.Dir(a.root)
	if ok, err := a.host.inspect(parent, true); err != nil {
		return err
	} else if !ok {
		return machineFailf(MachineReparseExitCode, "%s does not exist", parent)
	}
	rootExists, err := a.host.inspect(a.root, true)
	if err != nil {
		return err
	}
	if !rootExists {
		return machineFailf(MachineNotOwnedExitCode, "target directory %s does not exist", a.root)
	}
	dirs := append([]string{MachineAppDirName, MachineOldDirName, MachineStagingDirName}, a.backups(MachineAppDirName)...)
	for _, d := range dirs {
		if _, err := a.host.inspect(a.path(d), true); err != nil {
			return err
		}
	}
	files := []string{
		installer.MarkerFile + ".tmp", MachineStagingMarkerFile, MachineStagingMarkerFile + ".tmp",
		installer.UninstallerName,
		filepath.Join(MachineAppDirName, "chrome.exe"), filepath.Join(MachineAppDirName, "zan-version.json"),
		filepath.Join(MachineAppDirName, "ZanLauncher.exe"), filepath.Join(MachineAppDirName, "zan-updater.exe"),
	}
	for _, name := range machineDeltaRootFiles {
		files = append(files, name, name+".new")
		files = append(files, a.backups(name)...)
	}
	for _, f := range files {
		if _, err := a.host.inspect(a.path(f), false); err != nil {
			return err
		}
	}
	if !hasMachineMarkerFile(a.path(installer.MarkerFile)) {
		return machineFailf(MachineNotOwnedExitCode, "%s is missing a valid %s", a.root, installer.MarkerFile)
	}
	if fi, err := os.Lstat(a.path(installer.UninstallerName)); err != nil || !fi.Mode().IsRegular() {
		return machineFailf(MachineStageFailedExitCode, "%s is missing %s; run full Zan Setup to repair", a.root, installer.UninstallerName)
	}
	return nil
}

func (a machineDeltaActivator) checkNotRunning() error {
	for _, f := range []string{"chrome.exe", "chrome.dll", "zan_invar_shell.dll"} {
		p := filepath.Join(a.root, MachineAppDirName, f)
		if a.host.locked(p) {
			return machineFailf(MachineBrowserRunningExitCode, "Zan is currently running (%s is in use); close all Zan windows and try again", p)
		}
	}
	return nil
}

func (a machineDeltaActivator) writeStagingMarker(version, sha string) error {
	tmp := a.path(MachineStagingMarkerFile + ".tmp")
	body := "zan=" + version + "\r\n" + MachineLayoutMarkerLine + "\r\n"
	if sha != "" {
		body += "sha256=" + strings.ToLower(sha) + "\r\n"
	}
	if err := writeMachineFileSynced(tmp, strings.NewReader(body)); err != nil {
		return machineFailf(MachineMarkerFailedExitCode, "write %s: %v", MachineStagingMarkerFile, err)
	}
	if err := os.Rename(tmp, a.path(MachineStagingMarkerFile)); err != nil {
		_ = os.Remove(tmp)
		return machineFailf(MachineMarkerFailedExitCode, "commit %s: %v", MachineStagingMarkerFile, err)
	}
	return nil
}

func (a machineDeltaActivator) apply(req MachineDeltaRequest) error {
	if err := installer.ValidateVersion(req.TargetVersion); err != nil {
		return machineFailf(MachineStageFailedExitCode, "%v", err)
	}
	if !isHexSHA256(req.FromTreeSHA256) || !isHexSHA256(req.ToTreeSHA256) {
		return machineFailf(MachineStageFailedExitCode, "invalid delta tree sha256")
	}
	if err := a.checkTree(); err != nil {
		return err
	}
	if err := a.checkNotRunning(); err != nil {
		return err
	}

	app := a.path(MachineAppDirName)
	staging := a.path(MachineStagingDirName)
	baseSHA, err := tree.HashInstalledDeltaBase(app, "win32-x64")
	if err != nil {
		return machineFailf(MachineStageFailedExitCode, "scan installed delta base: %v", err)
	}
	if baseSHA != req.FromTreeSHA256 {
		return machineFailf(MachineStageFailedExitCode, "installed delta base hash mismatch: got %s want %s", baseSHA, req.FromTreeSHA256)
	}

	prevMarker, prevMarkerErr := os.ReadFile(a.path(MachineStagingMarkerFile))
	if err := a.writeStagingMarker(req.TargetVersion, req.StagingSHA256); err != nil {
		return err
	}
	abandon := func(err error) error {
		_ = os.RemoveAll(staging)
		if prevMarkerErr == nil {
			_ = os.WriteFile(a.path(MachineStagingMarkerFile), prevMarker, 0o644)
		} else {
			_ = os.Remove(a.path(MachineStagingMarkerFile))
		}
		return err
	}
	stageFail := func(format string, args ...any) error {
		return abandon(machineFailf(MachineStageFailedExitCode, "failed to stage delta for Zan %s (existing installation preserved): %s", req.TargetVersion, fmt.Sprintf(format, args...)))
	}

	if err := os.RemoveAll(staging); err != nil {
		return stageFail("remove stale %s: %v", MachineStagingDirName, err)
	}
	if _, err := os.Lstat(staging); !errors.Is(err, os.ErrNotExist) {
		return stageFail("%s still exists", MachineStagingDirName)
	}

	if _, err := delta.ApplyDeltaWithTempDir(app, req.DeltaPath, staging, req.ToTreeSHA256, req.TempBaseDir); err != nil {
		return stageFail("apply delta: %v", err)
	}
	for _, reqFile := range []string{"chrome.exe", "zan-version.json", "ZanLauncher.exe", "zan-updater.exe"} {
		if st, err := os.Lstat(filepath.Join(staging, reqFile)); err != nil || !st.Mode().IsRegular() {
			return stageFail("reconstructed tree missing %s", reqFile)
		}
	}
	bv, err := ReadBundleVersion(filepath.Join(staging, "zan-version.json"))
	if err != nil {
		return stageFail("reconstructed zan-version.json invalid: %v", err)
	}
	if c, err := manifest.CompareSemver(bv.Version, req.TargetVersion); err != nil || c != 0 {
		return stageFail("reconstructed zan-version.json version %q does not match target %q", bv.Version, req.TargetVersion)
	}
	if err := a.host.grantAppContainer(staging); err != nil {
		return stageFail("grant AppContainer ACL: %v", err)
	}
	if err := a.checkNotRunning(); err != nil {
		return abandon(err)
	}

	type rootItem struct {
		name string
		src  func() (io.Reader, func(), error)
	}
	openSrc := func(p string) func() (io.Reader, func(), error) {
		return func() (io.Reader, func(), error) {
			f, err := os.Open(p)
			if err != nil {
				return nil, nil, err
			}
			return f, func() { _ = f.Close() }, nil
		}
	}
	items := []rootItem{
		{"ZanLauncher.exe", openSrc(filepath.Join(staging, "ZanLauncher.exe"))},
		{"zan-updater.exe", openSrc(filepath.Join(staging, "zan-updater.exe"))},
	}
	if ico := filepath.Join(staging, "zan.ico"); machinePathExists(ico) {
		items = append(items, rootItem{"zan.ico", openSrc(ico)})
	}
	markerBody := "zan=" + req.TargetVersion + "\r\n" + MachineLayoutMarkerLine + "\r\n"
	items = append(items, rootItem{installer.MarkerFile, func() (io.Reader, func(), error) {
		return strings.NewReader(markerBody), func() {}, nil
	}})

	discardPrepared := func() {
		for _, name := range machineDeltaRootFiles {
			_ = os.Remove(a.path(name + ".new"))
		}
	}
	for _, it := range items {
		r, done, err := it.src()
		if err != nil {
			discardPrepared()
			return stageFail("open %s: %v", it.name, err)
		}
		wErr := a.writeFile(a.path(it.name+".new"), r)
		done()
		if wErr != nil {
			discardPrepared()
			return stageFail("prepare %s: %v", it.name, wErr)
		}
	}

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
			return machineFailf(MachineStageFailedExitCode, "Zan %s could not be activated (%s) and rollback failed (%s); run Zan Setup to repair", req.TargetVersion, cause, strings.Join(undoErrs, "; "))
		}
		discardPrepared()
		return stageFail("%s", cause)
	}
	rotate := func(name string) error {
		slot, err := a.freeBackup(name)
		if err == nil {
			err = a.rename(a.path(name), a.path(slot))
		}
		if err != nil {
			return activateFail("rotate %s: %v", name, err)
		}
		undo = append(undo, func() error { return a.rename(a.path(slot), a.path(name)) })
		return nil
	}

	if machinePathExists(app) {
		if err := rotate(MachineAppDirName); err != nil {
			return err
		}
	}
	if err := a.rename(staging, app); err != nil {
		return activateFail("activate %s: %v", MachineAppDirName, err)
	}
	undo = append(undo, func() error { return a.rename(app, staging) })

	for _, it := range items {
		dst := a.path(it.name)
		if machinePathExists(dst) {
			if err := rotate(it.name); err != nil {
				return err
			}
		}
		if err := a.rename(dst+".new", dst); err != nil {
			return activateFail("install %s: %v", it.name, err)
		}
		undo = append(undo, func() error { return a.remove(dst) })
	}

	if err := a.host.updateUninstallMeta(a.root, req.TargetVersion, calcMachineDirSizeKB(app)); err != nil {
		return activateFail("update Windows uninstall metadata: %v", err)
	}

	for _, slot := range a.backups(MachineAppDirName) {
		_ = os.RemoveAll(a.path(slot))
	}
	for _, name := range machineDeltaRootFiles {
		for _, slot := range a.backups(name) {
			_ = os.Remove(a.path(slot))
		}
	}
	if err := a.remove(a.path(MachineStagingMarkerFile)); err != nil && !errors.Is(err, os.ErrNotExist) {
		return machineFailf(MachineMarkerFailedExitCode, "remove %s: %v", MachineStagingMarkerFile, err)
	}
	_ = os.Remove(a.path(MachineStagingMarkerFile + ".tmp"))
	return nil
}

func machinePathExists(p string) bool {
	_, err := os.Lstat(p)
	return err == nil
}

func writeMachineFileSynced(dst string, src io.Reader) error {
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

func calcMachineDirSizeKB(dir string) uint32 {
	var total int64
	_ = filepath.Walk(dir, func(_ string, info os.FileInfo, err error) error {
		if err == nil && !info.IsDir() {
			total += info.Size()
		}
		return nil
	})
	kb := total / 1024
	if kb < 0 {
		return 0
	}
	return uint32(kb)
}
