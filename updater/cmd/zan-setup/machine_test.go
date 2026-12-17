package main

import (
	"errors"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/installer"
)

type fakeMachineHost struct {
	inspectErr  map[string]int
	lockedPaths map[string]bool
	grantErr    error
	registerErr error
	registered  []string
	unregisters int
	desktop     bool
}

func newFakeMachineHost() *fakeMachineHost {
	return &fakeMachineHost{inspectErr: map[string]int{}, lockedPaths: map[string]bool{}}
}

func (h *fakeMachineHost) inspect(path string, _ bool) (bool, error) {
	_, err := os.Lstat(path)
	exists := err == nil
	if code, ok := h.inspectErr[filepath.Clean(path)]; ok {
		return exists, failf(code, "fake inspect failure on %s", path)
	}
	return exists, nil
}

func (h *fakeMachineHost) locked(path string) bool { return h.lockedPaths[filepath.Clean(path)] }

func (h *fakeMachineHost) grantAppContainer(string) error { return h.grantErr }

func (h *fakeMachineHost) register(root, version string, desktop bool) error {
	if h.registerErr != nil {
		return h.registerErr
	}
	h.registered = append(h.registered, root+"|"+version)
	h.desktop = desktop
	return nil
}

func (h *fakeMachineHost) unregister(string) error {
	h.unregisters++
	return nil
}

type machineFixture struct {
	t    *testing.T
	dir  string
	stub []byte
	m    machineLayout
	host *fakeMachineHost
}

const machineStub = "zan-setup machine stub"

// Reuse only the immutable output of packing an intact, fixed release tree.
// Every test still gets its own writable installer, source files and stub.
var machinePackages sync.Map // version -> machinePackage

type machinePackage struct {
	data    []byte
	trailer installer.Trailer
}

func newMachineFixture(t *testing.T) *machineFixture {
	t.Helper()
	dir := t.TempDir()
	pf := filepath.Join(dir, "Program Files")
	if err := os.MkdirAll(pf, 0o755); err != nil {
		t.Fatal(err)
	}
	host := newFakeMachineHost()
	return &machineFixture{t: t, dir: dir, stub: []byte(machineStub), m: newMachineLayout(pf, host), host: host}
}

// pack builds a ZANSFX02 installer of version whose payload is the release
// tree zan-installer.nsi installs (minus files listed in omit).
func (f *machineFixture) pack(version string, omit ...string) (string, installer.Trailer) {
	f.t.Helper()
	src := filepath.Join(f.dir, "src-"+version+strings.Join(omit, "-"))
	files := map[string]string{
		"chrome.exe":        "chrome " + version,
		"chrome.dll":        "dll " + version,
		"ZanLauncher.exe":   "launcher " + version,
		"zan-updater.exe":   "updater " + version,
		"zan.ico":           "ico",
		"zan-version.json":  `{"version":"` + version + `","platform":"win32-x64"}`,
		"locales/en-US.pak": "pak",
	}
	for _, o := range omit {
		delete(files, o)
	}
	for rel, body := range files {
		p := filepath.Join(src, filepath.FromSlash(rel))
		if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
			f.t.Fatal(err)
		}
		if err := os.WriteFile(p, []byte(body), 0o644); err != nil {
			f.t.Fatal(err)
		}
	}
	stub := filepath.Join(f.dir, "stub.exe")
	if err := os.WriteFile(stub, f.stub, 0o644); err != nil {
		f.t.Fatal(err)
	}
	out := filepath.Join(f.dir, "Zan-Setup-"+version+strings.Join(omit, "-")+".exe")
	cacheable := len(omit) == 0 && string(f.stub) == machineStub
	if cacheable {
		if value, ok := machinePackages.Load(version); ok {
			pkg := value.(machinePackage)
			if err := os.WriteFile(out, pkg.data, 0o644); err != nil {
				f.t.Fatal(err)
			}
			return out, pkg.trailer
		}
	}
	tr, err := installer.PackSFX(stub, "", src, version, out)
	if err != nil {
		f.t.Fatal(err)
	}
	if cacheable {
		data, err := os.ReadFile(out)
		if err != nil {
			f.t.Fatal(err)
		}
		machinePackages.Store(version, machinePackage{data, tr})
	}
	return out, tr
}

func (f *machineFixture) install(version string, omit ...string) error {
	exe, tr := f.pack(version, omit...)
	return f.m.install(exe, tr, machineInstallOptions{desktop: true})
}

func (f *machineFixture) mustInstall(version string) {
	f.t.Helper()
	if err := f.install(version); err != nil {
		f.t.Fatalf("install %s: %v", version, err)
	}
}

func (f *machineFixture) read(rel string) string {
	f.t.Helper()
	b, err := os.ReadFile(f.m.path(rel))
	if err != nil {
		f.t.Fatalf("read %s: %v", rel, err)
	}
	return string(b)
}

func (f *machineFixture) exists(rel string) bool { return pathExists(f.m.path(rel)) }

func (f *machineFixture) write(rel, body string) {
	f.t.Helper()
	p := f.m.path(rel)
	if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
		f.t.Fatal(err)
	}
	if err := os.WriteFile(p, []byte(body), 0o644); err != nil {
		f.t.Fatal(err)
	}
}

func wantCode(t *testing.T, err error, code int, what string) {
	t.Helper()
	if err == nil || exitCodeOf(err) != code {
		t.Fatalf("%s: got %v (code %d), want exit code %d", what, err, exitCodeOf(err), code)
	}
}

func TestMachineCheckFixedDir(t *testing.T) {
	t.Parallel()
	m := newMachineLayout(`C:\Program Files`, newFakeMachineHost())
	for _, ok := range []string{"", m.root, strings.ToUpper(m.root), m.root + string(filepath.Separator)} {
		if err := m.checkFixedDir(ok); err != nil {
			t.Errorf("checkFixedDir(%q) = %v", ok, err)
		}
	}
	wantCode(t, m.checkFixedDir(`D:\Zan`), rcCustomDir, "custom dir")
	wantCode(t, m.checkFixedDir(filepath.Join(m.root, "Application")), rcCustomDir, "subdirectory")
}

func TestMachineFreshInstallMatchesNSISLayout(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	for _, rel := range []string{
		"Application/chrome.exe", "Application/zan-version.json", "Application/zan-updater.exe", "Application/locales/en-US.pak",
		"ZanLauncher.exe", "zan-updater.exe", "zan.ico", ".zan-installed", "Uninstall.exe",
	} {
		if !f.exists(filepath.FromSlash(rel)) {
			t.Errorf("missing %s", rel)
		}
	}
	for _, rel := range []string{"current.json", "Application.old", "Application.staging", ".zan-staging", ".zan-staging.tmp", ".zan-installed.tmp", "ZanLauncher.exe.old"} {
		if f.exists(rel) {
			t.Errorf("unexpected %s", rel)
		}
	}
	if got, want := f.read(".zan-installed"), "zan=0.4.6\r\nlayout=machine-application-v1\r\n"; got != want {
		t.Errorf(".zan-installed = %q, want %q", got, want)
	}
	if got := f.read("ZanLauncher.exe"); got != "launcher 0.4.6" {
		t.Errorf("root ZanLauncher.exe = %q", got)
	}
	if got := f.read("Uninstall.exe"); got != string(f.stub) {
		t.Errorf("Uninstall.exe is not the stub cut out of the installer: %q", got)
	}
	if strings.Join(f.host.registered, ",") != f.m.root+"|0.4.6" || !f.host.desktop {
		t.Errorf("register calls = %v desktop=%v", f.host.registered, f.host.desktop)
	}
}

func TestMachineUpgradeRotatesRootBinariesAndDropsOldTree(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	f.mustInstall("0.4.7")
	if got := f.read("Application/zan-version.json"); !strings.Contains(got, `"0.4.7"`) {
		t.Fatalf("zan-version.json = %s", got)
	}
	for name, want := range map[string]string{"ZanLauncher.exe": "launcher 0.4.7", "zan-updater.exe": "updater 0.4.7"} {
		if got := f.read(name); got != want {
			t.Errorf("%s = %q, want %q", name, got, want)
		}
	}
	for _, rel := range []string{"Application.old", "ZanLauncher.exe.old", "zan-updater.exe.old", ".zan-staging"} {
		if f.exists(rel) {
			t.Errorf("leftover %s after upgrade", rel)
		}
	}
}

// An install that zan-installer.nsi wrote (no SFX ever ran there) upgrades in place.
func TestMachineUpgradesNSISInstall(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.write("Application/chrome.exe", "nsis chrome")
	f.write("Application/zan-version.json", `{"version":"0.4.9"}`)
	f.write("ZanLauncher.exe", "nsis launcher")
	f.write("zan-updater.exe", "nsis updater")
	f.write("zan.ico", "ico")
	f.write("Uninstall.exe", "nsis uninstaller")
	f.write(".zan-installed", "zan=0.4.9\r\nlayout=machine-application-v1\r\n")
	f.mustInstall("0.5.0")
	if got := f.read("Uninstall.exe"); got != string(f.stub) {
		t.Errorf("Uninstall.exe = %q, want the SFX stub", got)
	}
	if got := f.read(".zan-installed"); got != "zan=0.5.0\r\nlayout=machine-application-v1\r\n" {
		t.Errorf(".zan-installed = %q", got)
	}
}

func TestMachineRefusesWhileBrowserRuns(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	for _, locked := range []string{"chrome.exe", "chrome.dll", "zan_invar_shell.dll"} {
		f.host.lockedPaths = map[string]bool{filepath.Join(f.m.root, "Application", locked): true}
		wantCode(t, f.install("0.4.7"), rcBrowserRunning, "locked "+locked)
		if got := f.read("Application/zan-version.json"); !strings.Contains(got, `"0.4.6"`) {
			t.Fatalf("version changed while %s was locked: %s", locked, got)
		}
		if f.exists("Application.staging") || f.exists("Application.old") {
			t.Fatalf("leftover swap directories after refusing with %s locked", locked)
		}
	}
}

func TestMachineRefusesUnownedDirectory(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.write("foreign.txt", "keep")
	wantCode(t, f.install("0.4.6"), rcNotOwned, "unowned dir")
	if f.read("foreign.txt") != "keep" || f.exists("Application") || f.exists(".zan-staging") {
		t.Fatal("refused install touched the unowned directory")
	}

	f.write(".zan-staging.tmp", "")
	wantCode(t, f.install("0.4.6"), rcNotOwned, ".zan-staging.tmp beside a foreign file")
	if err := os.Remove(f.m.path("foreign.txt")); err != nil {
		t.Fatal(err)
	}
	f.mustInstall("0.4.6")
	if f.exists(".zan-staging.tmp") {
		t.Fatal(".zan-staging.tmp left after recovering an interrupted first install")
	}
}

func TestMachineInspectFailuresStopBeforeAnyChange(t *testing.T) {
	t.Parallel()
	for _, tc := range []struct {
		rel  string
		code int
	}{
		{"", rcReparse},
		{"Application", rcUnsafeACL},
		{"Application.old", rcReparse},
		{"ZanLauncher.exe", rcUnsafeACL},
		{".zan-installed", rcUnsafeACL},
		{"Application/chrome.exe", rcUnsafeACL},
	} {
		f := newMachineFixture(t)
		f.mustInstall("0.4.6")
		f.host.registered = nil
		f.host.inspectErr[filepath.Clean(f.m.path(tc.rel))] = tc.code
		wantCode(t, f.install("0.4.7"), tc.code, "install with bad "+tc.rel)
		wantCode(t, f.m.uninstall(), tc.code, "uninstall with bad "+tc.rel)
		if !strings.Contains(f.read("Application/zan-version.json"), `"0.4.6"`) || f.exists(".zan-staging") || f.host.unregisters != 0 || len(f.host.registered) != 0 {
			t.Fatalf("%s: refused run changed the installation", tc.rel)
		}
	}

	f := newMachineFixture(t)
	f.host.inspectErr[filepath.Clean(f.m.pf)] = rcReparse
	wantCode(t, f.install("0.4.6"), rcReparse, "Program Files reparse point")
	if f.exists("") {
		t.Fatal("root created under a rejected Program Files")
	}
}

func TestMachineRecoversEverySwapCrashPoint(t *testing.T) {
	t.Parallel()
	// BP1: interrupted while staging.
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	f.write("Application.staging/partial.tmp", "partial")
	f.mustInstall("0.4.7")
	if f.exists("Application.staging") {
		t.Fatal("BP1: staging left behind")
	}

	// BP2: between Application -> Application.old and Application.staging -> Application.
	f = newMachineFixture(t)
	f.mustInstall("0.4.6")
	if err := os.Rename(f.m.path("Application"), f.m.path("Application.old")); err != nil {
		t.Fatal(err)
	}
	f.mustInstall("0.4.7")
	if !f.exists("Application/chrome.exe") || f.exists("Application.old") {
		t.Fatal("BP2: not converged")
	}

	// BP2 with a partial Application: it is replaced, never by Application.old.
	f = newMachineFixture(t)
	f.mustInstall("0.4.6")
	if err := os.Rename(f.m.path("Application"), f.m.path("Application.old")); err != nil {
		t.Fatal(err)
	}
	f.write("Application/locked.tmp", "x")
	f.mustInstall("0.4.7")
	if f.exists("Application/locked.tmp") || !strings.Contains(f.read("Application/zan-version.json"), `"0.4.7"`) {
		t.Fatal("BP2 partial: Application not staged fresh")
	}

	// BP3: after the swap, before Application.old was removed.
	f = newMachineFixture(t)
	f.mustInstall("0.4.6")
	f.write("Application.old/chrome.exe", "stale")
	f.mustInstall("0.4.7")
	if f.exists("Application.old") {
		t.Fatal("BP3: Application.old left behind")
	}
}

func TestMachineBadPayloadAndFailedStepsPreserveInstall(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	wantCode(t, f.install("0.4.7", "chrome.exe"), rcStageFailed, "payload without chrome.exe")
	wantCode(t, f.install("0.4.7", "zan-version.json"), rcStageFailed, "payload without zan-version.json")
	f.host.grantErr = errors.New("icacls failed")
	wantCode(t, f.install("0.4.7"), rcStageFailed, "AppContainer grant failure")
	f.host.grantErr = nil
	if !strings.Contains(f.read("Application/zan-version.json"), `"0.4.6"`) || f.exists("Application.staging") || f.read("ZanLauncher.exe") != "launcher 0.4.6" {
		t.Fatal("failed stage changed the committed installation")
	}

	f.host.registerErr = errors.New("HKLM denied")
	wantCode(t, f.install("0.4.7"), rcStageFailed, "registration failure")
	f.host.registerErr = nil
	f.mustInstall("0.4.7")
	if f.exists("Application.old") || f.exists(".zan-staging") {
		t.Fatal("retry after a registration failure did not converge")
	}
}

// snapshot is every file under the root by relative path, without the
// in-progress .zan-staging marker that a refused run is allowed to leave and
// the scratch a run writes before it touches anything (<name>.new, Application.staging).
func (f *machineFixture) snapshot() map[string]string {
	f.t.Helper()
	out := map[string]string{}
	if !f.exists("") {
		return out
	}
	err := filepath.WalkDir(f.m.root, func(p string, d fs.DirEntry, err error) error {
		if err != nil || d.IsDir() {
			return err
		}
		rel, _ := filepath.Rel(f.m.root, p)
		if rel == machineStagingMarker || strings.HasSuffix(rel, ".new") || strings.HasPrefix(filepath.ToSlash(rel), machineAppStaging+"/") {
			return nil
		}
		b, err := os.ReadFile(p)
		out[filepath.ToSlash(rel)] = string(b)
		return err
	})
	if err != nil {
		f.t.Fatal(err)
	}
	return out
}

func sameTree(t *testing.T, what string, got, want map[string]string) {
	t.Helper()
	for k, v := range want {
		if got[k] != v {
			t.Errorf("%s: %s = %q, want %q", what, k, got[k], v)
		}
	}
	for k := range got {
		if _, ok := want[k]; !ok {
			t.Errorf("%s: unexpected %s", what, k)
		}
	}
}

// A full disk or a refused rename anywhere after staging leaves the previous
// install exactly as it was: Application, root binaries, Uninstall.exe and marker.
func TestMachineActivationFailuresRollBack(t *testing.T) {
	t.Parallel()
	enospc := func(match string) func(string, io.Reader) error {
		return func(dst string, src io.Reader) error {
			if filepath.Base(dst) == match {
				return &os.PathError{Op: "write", Path: dst, Err: syscall.ENOSPC}
			}
			return writeFileSynced(dst, src)
		}
	}
	refuse := func(from, to string) func(string, string) error {
		return func(o, n string) error {
			if filepath.Base(o) == from && filepath.Base(n) == to {
				return &os.LinkError{Op: "rename", Old: o, New: n, Err: syscall.EACCES}
			}
			return os.Rename(o, n)
		}
	}
	cases := []struct {
		name     string
		write    func(string, io.Reader) error
		rename   func(string, string) error
		register error
	}{
		{name: "ENOSPC ZanLauncher.exe", write: enospc("ZanLauncher.exe.new")},
		{name: "ENOSPC zan-updater.exe", write: enospc("zan-updater.exe.new")},
		{name: "ENOSPC Uninstall.exe", write: enospc("Uninstall.exe.new")},
		{name: "ENOSPC marker", write: enospc(".zan-installed.new")},
		{name: "rotate Application", rename: refuse("Application", "Application.old")},
		{name: "activate Application", rename: refuse("Application.staging", "Application")},
		{name: "rotate zan-updater.exe", rename: refuse("zan-updater.exe", "zan-updater.exe.old")},
		{name: "install ZanLauncher.exe", rename: refuse("ZanLauncher.exe.new", "ZanLauncher.exe")},
		{name: "commit marker", rename: refuse(".zan-installed.new", ".zan-installed")},
		{name: "registration", register: errors.New("HKLM denied")},
	}
	for _, tc := range cases {
		for _, fresh := range []bool{false, true} {
			f := newMachineFixture(t)
			if !fresh {
				f.mustInstall("0.4.6")
			}
			before := f.snapshot()
			f.host.registered = nil
			if tc.write != nil {
				f.m.writeFile = tc.write
			}
			if tc.rename != nil {
				f.m.rename = tc.rename
			}
			f.host.registerErr = tc.register
			err := f.install("0.4.7")
			if fresh && strings.HasPrefix(tc.name, "rotate ") {
				if err != nil {
					t.Fatalf("%s: a first install has nothing to rotate, got %v", tc.name, err)
				}
				continue
			}
			wantCode(t, err, rcStageFailed, tc.name)
			what := tc.name
			if fresh {
				what += " (first install)"
			}
			sameTree(t, what, f.snapshot(), before)

			f.m.writeFile, f.m.rename, f.host.registerErr = writeFileSynced, os.Rename, nil
			f.mustInstall("0.4.7")
			if got := f.read("ZanLauncher.exe"); got != "launcher 0.4.7" {
				t.Fatalf("%s: retry left ZanLauncher.exe = %q", what, got)
			}
		}
	}
}

// An activation that stops half way (here: zan-updater.exe rotated to .old,
// its .new refused, and every undo refused too, the state a power cut leaves)
// is reported as needing repair, not as preserved. Its backups then survive a
// retry that fails on a full disk, and a retry with room converges.
func TestMachineInterruptedActivationKeepsBackupsUntilCommit(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")

	stopped := false
	f.m.rename = func(o, n string) error {
		if stopped {
			return &os.LinkError{Op: "rename", Old: o, New: n, Err: syscall.EACCES}
		}
		if filepath.Base(o) == "zan-updater.exe.new" {
			stopped = true
			return &os.LinkError{Op: "rename", Old: o, New: n, Err: syscall.EIO}
		}
		return os.Rename(o, n)
	}
	f.m.remove = func(p string) error {
		if stopped {
			return &os.PathError{Op: "remove", Path: p, Err: syscall.EACCES}
		}
		return os.Remove(p)
	}
	err := f.install("0.4.7")
	wantCode(t, err, rcStageFailed, "interrupted activation")
	if msg := err.Error(); !strings.Contains(msg, "needs repair") || strings.Contains(msg, "preserved") {
		t.Fatalf("a failed rollback must say Zan needs repair, not that it was preserved: %s", msg)
	}
	interrupted := map[string]string{
		"zan-updater.exe.old":              "updater 0.4.6",
		"ZanLauncher.exe.old":              "launcher 0.4.6",
		"ZanLauncher.exe":                  "launcher 0.4.7",
		"Application.old/zan-version.json": `{"version":"0.4.6","platform":"win32-x64"}`,
		".zan-installed":                   "zan=0.4.6\r\nlayout=machine-application-v1\r\n",
	}
	check := func(what string) {
		t.Helper()
		got := f.snapshot()
		for k, v := range interrupted {
			if got[k] != v {
				t.Fatalf("%s: %s = %q, want %q", what, k, got[k], v)
			}
		}
	}
	check("after the interruption")
	if f.exists("zan-updater.exe") {
		t.Fatal("the interruption was meant to leave zan-updater.exe missing")
	}

	f.m.rename, f.m.remove = os.Rename, os.Remove
	f.m.writeFile = func(dst string, src io.Reader) error {
		if filepath.Base(dst) == "zan-updater.exe.new" {
			return &os.PathError{Op: "write", Path: dst, Err: syscall.ENOSPC}
		}
		return writeFileSynced(dst, src)
	}
	wantCode(t, f.install("0.4.7"), rcStageFailed, "retry on a full disk")
	check("after a retry on a full disk")

	f.m.writeFile = writeFileSynced
	f.mustInstall("0.4.7")
	for name, want := range map[string]string{"ZanLauncher.exe": "launcher 0.4.7", "zan-updater.exe": "updater 0.4.7", ".zan-installed": "zan=0.4.7\r\nlayout=machine-application-v1\r\n"} {
		if got := f.read(name); got != want {
			t.Errorf("after the retry with room: %s = %q, want %q", name, got, want)
		}
	}
	for _, rel := range []string{"Application.old", "ZanLauncher.exe.old", "zan-updater.exe.old", "zan-updater.exe.new", ".zan-installed.old", ".zan-staging"} {
		if f.exists(rel) {
			t.Errorf("after the retry with room: leftover %s", rel)
		}
	}
}

// A rollback step that fails is reported, and what it left is kept for repair.
func TestMachineFailedRollbackIsReported(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	f.m.rename = func(o, n string) error {
		switch {
		case filepath.Base(o) == "ZanLauncher.exe.new":
			return &os.LinkError{Op: "rename", Old: o, New: n, Err: syscall.EACCES}
		case filepath.Base(o) == "Application.old" && filepath.Base(n) == "Application":
			return &os.LinkError{Op: "rename", Old: o, New: n, Err: syscall.EACCES}
		}
		return os.Rename(o, n)
	}
	err := f.install("0.4.7")
	wantCode(t, err, rcStageFailed, "double fault")
	if msg := err.Error(); !strings.Contains(msg, "rolling back failed") || strings.Contains(msg, "preserved") {
		t.Fatalf("double fault message: %s", msg)
	}
	if !strings.Contains(f.read("Application.old/zan-version.json"), `"0.4.6"`) || f.read("ZanLauncher.exe") != "launcher 0.4.6" || f.read(".zan-installed") != "zan=0.4.6\r\nlayout=machine-application-v1\r\n" {
		t.Fatal("double fault: the previous version's files were not kept")
	}
	f.m.rename = os.Rename
	f.mustInstall("0.4.7")
	if f.exists("Application.old") || f.read("ZanLauncher.exe") != "launcher 0.4.7" {
		t.Fatal("retry after a double fault did not converge")
	}
}

// The states a stopped activation leaves (the reviewer's three: a power cut
// right after zan-updater.exe went to its backup, the same on a same-version
// repair, and a rollback that undid everything but zan-updater.exe) survive
// every way the next run can fail, byte for byte, live Application and the
// only zan-updater.exe backup included; a run that can finish then converges.
func TestMachineRetriesAfterAnInterruptionKeepEveryFile(t *testing.T) {
	t.Parallel()
	type retry struct {
		name     string
		cancel   bool
		write    string
		from, to string
		register bool
	}
	retries := []retry{
		{name: "cancelled", cancel: true},
		{name: "ENOSPC zan-updater.exe", write: "zan-updater.exe.new"},
		{name: "ENOSPC marker", write: ".zan-installed.new"},
		{name: "activate Application refused", from: "Application.staging", to: "Application"},
		{name: "install ZanLauncher.exe refused", from: "ZanLauncher.exe.new", to: "ZanLauncher.exe"},
		{name: "commit marker refused", from: ".zan-installed.new", to: ".zan-installed"},
		{name: "registration failed", register: true},
	}
	for _, mode := range []string{"upgrade", "same-version", "partial-undo"} {
		version := "0.4.7"
		if mode == "same-version" {
			version = "0.4.6"
		}
		cut := func(t *testing.T) *machineFixture {
			f := newMachineFixture(t)
			f.mustInstall("0.4.6")
			f.m.rename = func(o, n string) error {
				switch filepath.Base(o) {
				case "zan-updater.exe.new":
					if mode == "partial-undo" {
						return syscall.EACCES
					}
					panic("power cut")
				case "zan-updater.exe.old":
					return syscall.EACCES
				}
				return os.Rename(o, n)
			}
			func() {
				defer func() {
					if r := recover(); r != nil && r != "power cut" {
						panic(r)
					}
				}()
				wantCode(t, f.install(version), rcStageFailed, mode+" interruption")
			}()
			f.m.rename = os.Rename
			if f.exists("zan-updater.exe") || f.read("zan-updater.exe.old") != "updater 0.4.6" {
				t.Fatalf("%s: the interruption did not leave zan-updater.exe only in its backup", mode)
			}
			return f
		}
		for _, r := range retries {
			t.Run(mode+"/"+r.name, func(t *testing.T) {
				f := cut(t)
				before := f.snapshot()
				appLive := f.exists("Application/chrome.exe")
				if r.write != "" {
					f.m.writeFile = func(dst string, src io.Reader) error {
						if filepath.Base(dst) == r.write {
							return &os.PathError{Op: "write", Path: dst, Err: syscall.ENOSPC}
						}
						return writeFileSynced(dst, src)
					}
				}
				if r.from != "" {
					f.m.rename = func(o, n string) error {
						if filepath.Base(o) == r.from && filepath.Base(n) == r.to {
							return &os.LinkError{Op: "rename", Old: o, New: n, Err: syscall.EACCES}
						}
						return os.Rename(o, n)
					}
				}
				if r.register {
					f.host.registerErr = errors.New("HKLM denied")
				}
				exe, tr := f.pack(version)
				o := machineInstallOptions{desktop: true}
				if r.cancel {
					c := make(chan struct{})
					close(c)
					o.cancel = c
				}
				err := f.m.install(exe, tr, o)
				if r.cancel {
					if !errors.Is(err, installer.ErrInstallCancelled) {
						t.Fatalf("cancelled retry = %v", err)
					}
				} else {
					wantCode(t, err, rcStageFailed, r.name)
					if !strings.Contains(err.Error(), "preserved") {
						t.Fatalf("a clean rollback should say the installation was preserved: %v", err)
					}
				}
				sameTree(t, r.name, f.snapshot(), before)
				if f.read("zan-updater.exe.old") != "updater 0.4.6" || f.exists("Application/chrome.exe") != appLive {
					t.Fatal("the retry lost the zan-updater.exe backup or the live Application")
				}

				f.m.writeFile, f.m.rename, f.host.registerErr = writeFileSynced, os.Rename, nil
				f.mustInstall(version)
				if got := f.read("zan-updater.exe"); got != "updater "+version {
					t.Fatalf("converged zan-updater.exe = %q", got)
				}
				for rel := range f.snapshot() {
					if strings.Contains(rel, ".old") {
						t.Errorf("backup %s left after the commit", rel)
					}
				}
			})
		}
	}
}

// A payload file that cannot be flushed fails the run before any live rename.
func TestMachinePayloadSyncFailureTouchesNothingLive(t *testing.T) {
	// Keep serial: this test replaces installer.SyncExtractedFile until the deferred restore.
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	f.write("zan-updater.exe.old", "updater 0.4.5")
	f.write("Application.old/chrome.exe", "chrome 0.4.5")
	before := f.snapshot()
	renames := 0
	f.m.rename = func(o, n string) error {
		renames++
		return os.Rename(o, n)
	}
	defer func(orig func(*os.File) error) { installer.SyncExtractedFile = orig }(installer.SyncExtractedFile)
	installer.SyncExtractedFile = func(out *os.File) error {
		if filepath.Base(out.Name()) == "chrome.dll" {
			return &os.PathError{Op: "sync", Path: out.Name(), Err: syscall.EIO}
		}
		return out.Sync()
	}
	wantCode(t, f.install("0.4.7"), rcStageFailed, "chrome.dll sync failure")
	if renames != 0 {
		t.Fatalf("%d live renames after a payload sync failure", renames)
	}
	sameTree(t, "payload sync failure", f.snapshot(), before)
	if f.exists("Application.staging") {
		t.Fatal("Application.staging left behind")
	}

	installer.SyncExtractedFile = func(out *os.File) error { return out.Sync() }
	f.mustInstall("0.4.7")
	if got := f.read("Application/chrome.dll"); got != "dll 0.4.7" {
		t.Fatalf("retry: chrome.dll = %q", got)
	}
}

// Under the installer lock Setup checks the root again itself: it never lays
// its version over an unfinished newer activation (installed 6, Application 8,
// Setup 7) or over a half install of its own version by another installer.
func TestMachineSetupRefusesToUndoAnUnfinishedActivation(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	f.write("Application/zan-version.json", `{"version":"0.4.8"}`)
	f.write(".zan-staging", "zan=0.4.8\r\nlayout=machine-application-v1\r\nsha256=bbbb\r\n")
	before := f.snapshot()
	wantCode(t, f.install("0.4.7"), rcConflict, "Setup 7 over an unfinished 8")
	sameTree(t, "refused Setup 7", f.snapshot(), before)
	if got := f.read(".zan-staging"); !strings.Contains(got, "zan=0.4.8") {
		t.Fatalf("refused Setup rewrote .zan-staging: %q", got)
	}

	f.write("Application/zan-version.json", `{"version":"0.4.7"}`)
	f.write(".zan-staging", "zan=0.4.7\r\nlayout=machine-application-v1\r\nsha256=bbbb\r\n")
	wantCode(t, f.install("0.4.7"), rcConflict, "same version, different installer")

	// The installer that started it may finish it, and a committed tree may be replaced by any version.
	exe, tr := f.pack("0.4.7")
	sha, err := fileSHA256(exe)
	if err != nil {
		t.Fatal(err)
	}
	f.write(".zan-staging", "zan=0.4.7\r\nlayout=machine-application-v1\r\nsha256="+sha+"\r\n")
	if err := f.m.install(exe, tr, machineInstallOptions{desktop: true}); err != nil {
		t.Fatalf("resume by the same installer: %v", err)
	}
	if err := f.install("0.4.6"); err != nil {
		t.Fatalf("committed 0.4.7 replaced by 0.4.6 by hand: %v", err)
	}
}

// A /S Setup takes machine-apply's rows under the mutex, so whatever changed
// the root after machine-apply looked (here a 0.4.8 Setup run by hand between
// machine-apply's check and its 0.4.7 Setup) is never downgraded.
func TestMachineSilentSetupTakesMachineApplyRows(t *testing.T) {
	t.Parallel()
	silent := func(f *machineFixture, version string) error {
		exe, tr := f.pack(version)
		return f.m.install(exe, tr, machineInstallOptions{silent: true, desktop: true})
	}
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	f.mustInstall("0.4.8")
	before := f.snapshot()
	wantCode(t, silent(f, "0.4.7"), rcConflict, "0.4.7 /S over a committed 0.4.8")
	sameTree(t, "refused downgrade", f.snapshot(), before)
	if f.exists(".zan-staging") {
		t.Fatal("refused /S Setup wrote .zan-staging")
	}

	f.write("Application/zan-version.json", `{"version":"0.4.9"}`)
	f.write(".zan-installed", "zan=0.4.8\r\nlayout=machine-application-v1\r\n")
	wantCode(t, silent(f, "0.4.9"), rcConflict, "a tree of 0.4.9 nobody claims")

	f = newMachineFixture(t)
	f.mustInstall("0.4.7")
	f.write(".zan-staging", "zan=0.4.7\r\nlayout=machine-application-v1\r\nsha256=bbbb\r\n")
	wantCode(t, silent(f, "0.4.7"), rcConflict, "finished 0.4.7 with another installer's staging")
	_ = os.Remove(f.m.path(".zan-staging"))
	if err := silent(f, "0.4.7"); err != nil {
		t.Fatalf("same version finished is reinstalled: %v", err)
	}
	if err := silent(f, "0.4.8"); err != nil {
		t.Fatalf("plain upgrade: %v", err)
	}
	// A missing program never opens a way past a provable conflict: another installer's half
	// install of 0.4.9 cut while it rotated ZanLauncher.exe, or chrome.exe gone under a finished
	// 0.4.9 that carries another installer's staging.
	for _, gone := range []string{"ZanLauncher.exe", "Application/chrome.exe"} {
		g := newMachineFixture(t)
		g.mustInstall("0.4.8")
		if gone == "ZanLauncher.exe" {
			g.write("Application/zan-version.json", `{"version":"0.4.9"}`)
		} else {
			g.mustInstall("0.4.9")
		}
		g.write(".zan-staging", "zan=0.4.9\r\nlayout=machine-application-v1\r\nsha256=bbbb\r\n")
		if err := os.Rename(g.m.path(gone), g.m.path(gone)+".old"); err != nil {
			t.Fatal(err)
		}
		cut := g.snapshot()
		wantCode(t, silent(g, "0.4.9"), rcConflict, "missing "+gone+" under another installer's 0.4.9")
		sameTree(t, "missing "+gone, g.snapshot(), cut)
	}

	// Interactively a person may still go back to an older committed version.
	if err := f.install("0.4.7"); err != nil {
		t.Fatalf("interactive downgrade: %v", err)
	}
}

func TestMachineStagingMarkerNamesTheInstaller(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	exe, tr := f.pack("0.4.7")
	sha, _ := fileSHA256(exe)
	var during string
	o := machineInstallOptions{progress: func(pct int, _, _ string) {
		if pct == 86 {
			b, _ := os.ReadFile(f.m.path(".zan-staging"))
			during = string(b)
		}
	}}
	if err := f.m.install(exe, tr, o); err != nil {
		t.Fatal(err)
	}
	if want := "zan=0.4.7\r\nlayout=machine-application-v1\r\nsha256=" + sha + "\r\n"; during != want {
		t.Fatalf(".zan-staging during the install = %q, want %q", during, want)
	}
}

// Turned away before its activation (a browser that started while it unpacked,
// a cancel, a full rollback) a Setup leaves the .zan-staging that was there.
func TestMachineRefusalBeforeActivationRestoresStaging(t *testing.T) {
	t.Parallel()
	for _, prev := range []string{"", "zan=0.4.6\r\nlayout=machine-application-v1\r\n"} {
		f := newMachineFixture(t)
		f.mustInstall("0.4.6")
		if prev != "" {
			f.write(".zan-staging", prev)
		}
		before := f.snapshot()
		exe, tr := f.pack("0.4.7")
		o := machineInstallOptions{silent: true, progress: func(pct int, _, _ string) {
			if pct == 84 {
				f.host.lockedPaths[filepath.Join(f.m.root, "Application", "chrome.exe")] = true
			}
		}}
		wantCode(t, f.m.install(exe, tr, o), rcBrowserRunning, "browser started while unpacking")
		f.host.lockedPaths = map[string]bool{}
		sameTree(t, "late rc 3", f.snapshot(), before)
		got, err := os.ReadFile(f.m.path(".zan-staging"))
		if prev == "" && err == nil || prev != "" && string(got) != prev {
			t.Fatalf(".zan-staging after a late rc 3 = %q (%v), want %q", got, err, prev)
		}
	}
}

func TestMachineInstallCancelledBeforeActivation(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	exe, tr := f.pack("0.4.7")
	cancel := make(chan struct{})
	close(cancel)
	if err := f.m.install(exe, tr, machineInstallOptions{cancel: cancel}); !errors.Is(err, installer.ErrInstallCancelled) {
		t.Fatalf("cancelled install = %v", err)
	}
	if !strings.Contains(f.read("Application/zan-version.json"), `"0.4.6"`) || f.exists("Application.staging") {
		t.Fatal("cancelled install changed the installation")
	}
}

func TestMachineUninstall(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	wantCode(t, f.m.uninstall(), rcNotOwned, "uninstall without a root")

	f.mustInstall("0.4.6")
	f.write("ZanLauncher.exe.old", "old")
	f.write("Application.old/chrome.exe", "old")
	f.host.lockedPaths[filepath.Join(f.m.root, "Application", "chrome.exe")] = true
	wantCode(t, f.m.uninstall(), rcBrowserRunning, "uninstall while running")
	f.host.lockedPaths = map[string]bool{}

	if err := os.WriteFile(f.m.path(".zan-installed"), []byte("zan=0.4.6\r\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	wantCode(t, f.m.uninstall(), rcNotOwned, "uninstall with a per-user marker")
	f.write(".zan-installed", "zan=0.4.6\r\nlayout=machine-application-v1\r\n")

	f.write(".zan-staging", "zan=0.4.6\r\nlayout=machine-application-v1\r\n")
	if err := f.m.uninstall(); err != nil {
		t.Fatalf("uninstall: %v", err)
	}
	entries, _ := os.ReadDir(f.m.root)
	var left []string
	for _, e := range entries {
		left = append(left, e.Name())
	}
	if strings.Join(left, ",") != "Uninstall.exe" || f.host.unregisters != 1 {
		t.Fatalf("after uninstall root holds %v, unregister calls %d", left, f.host.unregisters)
	}
}

func TestCommandLineTail(t *testing.T) {
	for raw, want := range map[string]string{
		`"C:\Program Files\Zan\Uninstall.exe" /S _?=C:\Program Files\Zan`: `/S _?=C:\Program Files\Zan`,
		`C:\Temp\Zan-Setup.exe /S`:                         `/S`,
		`  "C:\a b\Zan-Setup.exe"`:                         ``,
		`Zan-Setup.exe`:                                    ``,
		`"C:\a b\Zan-Setup.exe"   /D=C:\Program Files\Zan`: `/D=C:\Program Files\Zan`,
	} {
		if got := commandLineTail(raw); got != want {
			t.Errorf("commandLineTail(%q) = %q, want %q", raw, got, want)
		}
	}
	opts := parseSetupArgs([]string{"--zan-elevated", "/S"}, `x.exe --zan-elevated /S`)
	if !opts.Elevated || !opts.Silent || opts.InstallDir != "" {
		t.Fatalf("parse --zan-elevated: %+v", opts)
	}
}

// Setup takes only the installer lock. machine-apply holds the update lock while
// it waits for Setup; Setup taking that one too would deadlock the pair.
func TestSetupNeverTakesTheUpdateLock(t *testing.T) {
	files, err := filepath.Glob("*.go")
	if err != nil {
		t.Fatal(err)
	}
	for _, f := range files {
		if strings.HasSuffix(f, "_test.go") {
			continue
		}
		src, err := os.ReadFile(f)
		if err != nil {
			t.Fatal(err)
		}
		for _, banned := range []string{"AcquireMachineUpdateLock", "EnsureAdminUpdaterDataDir", "KnownProgramData"} {
			if strings.Contains(string(src), banned) {
				t.Errorf("%s uses %s: Setup must never take or touch the update lock", f, banned)
			}
		}
	}
}

func TestMachineInteractiveRefusesUnfinishedHigherStagingCuts(t *testing.T) {
	t.Parallel()
	for _, cut := range []string{"before_swap", "mid_swap", "after_marker", "same_ver_other_sha"} {
		t.Run(cut, func(t *testing.T) {
			f := newMachineFixture(t)
			f.mustInstall("0.4.6")
			exe, tr := f.pack("0.4.7")
			if cut == "after_marker" {
				f.mustInstall("0.4.8")
			}
			stagingVer := "0.4.8"
			if cut == "same_ver_other_sha" {
				stagingVer = "v0.4.7"
			}
			f.write(".zan-staging", "zan="+stagingVer+"\r\nlayout=machine-application-v1\r\nsha256="+strings.Repeat("b", 64)+"\r\n")
			if cut == "mid_swap" {
				if err := os.Rename(f.m.path("Application"), f.m.path("Application.old")); err != nil {
					t.Fatal(err)
				}
			}
			before := f.snapshot()
			wantCode(t, f.m.install(exe, tr, machineInstallOptions{silent: true}), rcConflict, cut+" silent")
			wantCode(t, f.m.install(exe, tr, machineInstallOptions{}), rcConflict, cut+" interactive")
			sameTree(t, cut, f.snapshot(), before)
			if got := f.read(".zan-staging"); !strings.Contains(got, "zan="+stagingVer) {
				t.Fatalf("%s: .zan-staging modified: %q", cut, got)
			}
		})
	}
}

func TestMachinePayloadVersionMismatchRejectedBeforeSwap(t *testing.T) {
	t.Parallel()
	for _, tc := range []struct {
		name string
		body string
	}{
		{"mismatch", `{"version":"0.4.5"}`},
		{"empty_object", `{}`},
		{"broken_json", `{broken`},
	} {
		t.Run(tc.name, func(t *testing.T) {
			f := newMachineFixture(t)
			f.mustInstall("0.4.6")
			f.write("Application.old/chrome.exe", "chrome 0.4.5")
			before := f.snapshot()
			exe, _ := f.pack("0.4.7")
			src := filepath.Join(f.dir, "src-0.4.7")
			if err := os.WriteFile(filepath.Join(src, "zan-version.json"), []byte(tc.body), 0o644); err != nil {
				t.Fatal(err)
			}
			badExe := exe + "-" + tc.name
			tr, err := installer.PackSFX(filepath.Join(f.dir, "stub.exe"), "", src, "0.4.7", badExe)
			if err != nil {
				t.Fatal(err)
			}
			wantCode(t, f.m.install(badExe, tr, machineInstallOptions{silent: true}), rcStageFailed, tc.name)
			sameTree(t, tc.name, f.snapshot(), before)
			if f.exists("Application.staging") || f.exists(".zan-staging") {
				t.Fatalf("%s: staging artifacts left behind", tc.name)
			}
		})
	}
}

func TestMachineStagingMarkerRemoveFailureReturnsError(t *testing.T) {
	t.Parallel()
	f := newMachineFixture(t)
	f.mustInstall("0.4.6")
	exe, tr := f.pack("0.4.7")
	err := f.m.install(exe, tr, machineInstallOptions{
		silent: true,
		progress: func(p int, _, _ string) {
			if p == 94 {
				_ = os.Remove(f.m.path(".zan-staging"))
				f.write(".zan-staging/hold", "simulate refused delete")
			}
		},
	})
	wantCode(t, err, rcMarkerFailed, "refused .zan-staging delete must not return nil")
}
