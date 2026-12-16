package main

import (
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"time"

	"github.com/AFK-surf/zan/updater/internal/client"
	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
)

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: zan-updater <check|apply|machine-apply|relaunch|verify-boot|prepare-shell|status> [flags]")
		os.Exit(2)
	}
	sub := os.Args[1]
	args := os.Args[2:]
	var err error
	switch sub {
	case "check":
		err = runCheck(args)
	case "apply":
		code, applyErr := runApply(args)
		if applyErr != nil {
			fmt.Fprintln(os.Stderr, "zan-updater apply:", applyErr)
		}
		os.Exit(code)
	case "machine-apply":
		code, mErr := runMachineApply(args)
		if mErr != nil {
			fmt.Fprintln(os.Stderr, "zan-updater machine-apply:", mErr)
		}
		os.Exit(code)
	case "relaunch":
		err = runRelaunch(args)
	case "verify-boot":
		err = runVerifyBoot(args)
	case "prepare-shell":
		err = runPrepareShell(args)
	case "status":
		err = runStatus(args)
	default:
		fmt.Fprintf(os.Stderr, "unknown subcommand %q\n", sub)
		os.Exit(2)
	}
	if err != nil {
		fmt.Fprintf(os.Stderr, "zan-updater %s: %v\n", sub, err)
		os.Exit(1)
	}
}

// acquireCheckLock takes the check lock, trying up to `tries` times `wait` apart. The browser
// reads whether a check is running by taking this lock for an instant; without the retries a
// check starting in that instant would lose to the observer and quietly not run. Another
// updater really holding the lock still holds it after the last try: ok is false.
func acquireCheckLock(path string, tries int, wait time.Duration) (*state.FileLock, bool, error) {
	for i := 1; ; i++ {
		lock, ok, err := state.TryLock(path)
		if err != nil || ok || i >= tries {
			return lock, ok, err
		}
		time.Sleep(wait)
	}
}

func runCheck(args []string) error {
	fs := flag.NewFlagSet("check", flag.ExitOnError)
	userData := fs.String("user-data-dir", defaultUserDataDir(), "Zan User Data directory")
	bundleDir := fs.String("bundle-dir", "", "Active app bundle directory")
	installRoot := fs.String("install-root", "", "Install root directory (Zan.app on macOS, INSTDIR on Windows)")
	runningBundleDir := fs.String("running-bundle-dir", "", "Currently running app bundle directory (may differ under macOS App Translocation)")
	versionFile := fs.String("version-file", "", "Path to zan-version.json")
	baseURL := fs.String("base-url", "", "Optional override base URL")
	minInterval := fs.Duration("min-interval", 4*time.Hour, "Minimum interval between background checks")
	force := fs.Bool("force", false, "Ignore min-interval")
	watchPID := fs.Int("watch-pid", 0, "Browser PID to watch for exit-time swap (macOS)")
	startupDelay := fs.Duration("startup-delay", 0, "Initial delay before contacting update feed")
	_ = fs.Parse(args)

	paths := state.NewPaths(*userData)
	// A check that is not due yet exits before the startup delay: every browser launch
	// would otherwise leave an updater asleep for the whole delay only to find nothing to do.
	if checkedRecently(paths, *minInterval, *force) {
		return nil
	}

	if *startupDelay > 0 {
		time.Sleep(*startupDelay)
	}

	lock, ok, err := acquireCheckLock(paths.CheckLockFile, 5, 100*time.Millisecond)
	if err != nil || !ok {
		return err
	}
	defer lock.Unlock()

	// Asked again under the lock: another check may have finished during the delay.
	if checkedRecently(paths, *minInterval, *force) {
		return nil
	}

	bDir, instRoot, verFile := resolveBundleLocations(*bundleDir, *installRoot, *versionFile)
	machine := isMachineInstallerMode(instRoot)
	var machineState platform.MachineInstallState
	if machine {
		machineState = platform.ReadMachineInstallState(instRoot)
	}
	bv, err := readCheckBundleVersion(verFile, machine)
	if err != nil {
		if machineState.Committed == "" {
			return fmt.Errorf("read %s: %w", verFile, err)
		}
		// A machine install whose tree is gone still checks against its committed version.
		bv = state.BundleVersion{Version: machineState.Committed}
	}
	if bv.Platform == "" {
		bv.Platform = runtimePlatform()
	}

	cleanupOldInstallArtifacts(paths, instRoot)
	bv = committedBundleVersion(bv, instRoot, machine)

	runBundleDir := *runningBundleDir
	if runBundleDir == "" {
		runBundleDir = bDir
	}

	cfg := client.Config{
		Paths:                paths,
		Bundle:               bv,
		BundleDir:            bDir,
		InstallRoot:          instRoot,
		RunningBundleDir:     runBundleDir,
		CheckInstallWritable: makeWritableChecker(instRoot),
		VerifyStagedApp:      makeStagedVerifier(),
		ActivateWindowsApp:   makeWindowsActivator(paths, instRoot),
		MachineInstallerMode: machine,
	}
	if machine {
		cfg.MachineState = &machineState
	}
	if *baseURL != "" {
		cfg.BaseURLs = []string{*baseURL}
	}

	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Minute)
	defer cancel()

	res, err := client.CheckAndStage(ctx, cfg)
	if err != nil {
		return err
	}
	if machine && res != nil && res.Status.State == "up_to_date" {
		settleUpToDateMachine(paths, machineState, bv.Version)
	}
	if res != nil && res.Pending != nil && *watchPID > 0 {
		_ = waitAndApplyOnExit(paths, *res.Pending, *watchPID)
	}
	return nil
}

// checkedRecently: the last check finished less than minInterval ago, so a background check
// is not due. force or a zero interval always checks.
func checkedRecently(paths state.Paths, minInterval time.Duration, force bool) bool {
	if force || minInterval <= 0 {
		return false
	}
	st, err := state.LoadClientState(paths)
	if err != nil || st.LastCheckAt == "" {
		return false
	}
	last, err := time.Parse(time.RFC3339, st.LastCheckAt)
	return err == nil && time.Since(last) < minInterval
}

// readCheckBundleVersion reads zan-version.json for `zan-updater check`.
// Windows machine installs enforce the 32-byte ZANSFX02 trailer ceiling via
// ReadBundleVersion so Setup, state inspection and updater agree; non-machine
// installs (macOS and user-mode) allow longer preview version strings.
func readCheckBundleVersion(verFile string, machine bool) (state.BundleVersion, error) {
	if machine {
		return platform.ReadBundleVersion(verFile)
	}
	return platform.ReadBundleVersionFile(verFile)
}

// committedBundleVersion: in a machine install the version .zan-installed
// commits decides whether an update is due, not the tree in Application, so a
// Setup that swapped the tree and then failed is offered (and resumed) again.
func committedBundleVersion(bv state.BundleVersion, instRoot string, machine bool) state.BundleVersion {
	if !machine {
		return bv
	}
	if st := platform.ReadMachineInstallState(instRoot); st.Committed != "" && st.Committed != bv.Version {
		bv.Version = st.Committed
	}
	return bv
}

// settleUpToDateMachine finishes an up-to-date check of a machine install. One
// with its tree or a program gone is not up to date: only Zan Setup repairs it.
// A staged installer of the version now installed stays where it is, out of
// sight (About offers only a newer or a resumed one): it is what the next
// elevated machine-apply records the watermark from, should the last one have
// exited before it could.
func settleUpToDateMachine(p state.Paths, st platform.MachineInstallState, version string) {
	if st.Complete(version) {
		// A resume that has since finished: the offer goes, the material stays.
		var pending state.PendingAppUpdate
		if err := state.ReadJSON(p.PendingFile, &pending); err == nil && pending.Method == "installer" && platform.SameVersion(pending.Version, version) && pending.Resume {
			pending.Resume = false
			_ = state.WriteJSONAtomic(p.PendingFile, pending)
		}
		return
	}
	if st.Tree != "" && st.Intact {
		return
	}
	_ = state.WriteStatus(p, state.UpdateStatus{
		State: "error", CurrentVersion: version, CheckedAt: time.Now().UTC().Format(time.RFC3339),
		Message: "Zan's installation is incomplete. Download and run Zan Setup to repair it.",
	})
}

func runApply(args []string) (int, error) {
	fs := flag.NewFlagSet("apply", flag.ExitOnError)
	userData := fs.String("user-data-dir", defaultUserDataDir(), "Zan User Data directory")
	callerPID := fs.Int("caller-pid", 0, "Waiting ZanLauncher PID to exclude from bundle-busy check")
	installRoot := fs.String("install-root", "", "Expected install root to match pending.json (prevents cross-install swap)")
	runningBundleDir := fs.String("running-bundle-dir", "", "Currently running app bundle directory to include in bundle-busy check")
	_ = fs.Parse(args)

	paths := state.NewPaths(*userData)
	var pending state.PendingAppUpdate
	if err := state.ReadJSON(paths.PendingFile, &pending); err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return 2, nil
		}
		return 1, err
	}
	if *installRoot != "" && !state.SamePath(pending.InstallPath, *installRoot) {
		return 1, fmt.Errorf("pending update targets %q, refusing to apply for %q", pending.InstallPath, *installRoot)
	}
	if *runningBundleDir != "" && !state.SamePath(*runningBundleDir, pending.InstallPath) {
		pending.ExtraRunningPaths = append(pending.ExtraRunningPaths, *runningBundleDir)
	}
	if err := applyPendingNow(paths, pending, *callerPID); err != nil {
		var ce interface{ ExitCode() int }
		if errors.As(err, &ce) && ce.ExitCode() != 0 {
			return ce.ExitCode(), err
		}
		return 1, err
	}
	return 0, nil
}

func runVerifyBoot(args []string) error {
	fs := flag.NewFlagSet("verify-boot", flag.ExitOnError)
	userData := fs.String("user-data-dir", defaultUserDataDir(), "Zan User Data directory")
	shellVer := fs.String("shell-version", "", "Layer A shell version being verified")
	pid := fs.Int("pid", 0, "Browser PID to monitor")
	hold := fs.Duration("hold", 8*time.Second, "Minimum survival duration to mark shell healthy")
	_ = fs.Parse(args)

	if *pid <= 0 || *shellVer == "" {
		return errors.New("verify-boot requires --pid and --shell-version")
	}
	paths := state.NewPaths(*userData)
	return platform.VerifyBoot(paths, *shellVer, *pid, *hold, platform.OSProbe{})
}

func runPrepareShell(args []string) error {
	fs := flag.NewFlagSet("prepare-shell", flag.ExitOnError)
	userData := fs.String("user-data-dir", defaultUserDataDir(), "Zan User Data directory")
	bundledShell := fs.String("bundled-shell-dir", "", "Bundled zan-shell directory inside app")
	versionFile := fs.String("version-file", "", "Path to zan-version.json")
	_ = fs.Parse(args)

	if *bundledShell == "" {
		return errors.New("prepare-shell requires --bundled-shell-dir")
	}
	paths := state.NewPaths(*userData)
	var bv state.BundleVersion
	if *versionFile != "" {
		_ = state.ReadJSON(*versionFile, &bv)
	}
	if bv.Version == "" {
		bv.Version = "0.0.0"
	}

	selectedDir, selectedVer, usedLayerA, incremented := platform.ResolveShellSelection(
		paths, bv, *bundledShell, platform.OSProbe{},
	)
	runtimeDir, err := platform.MaterializeShellRuntime(paths, selectedDir)
	if err != nil {
		runtimeDir = selectedDir
	}

	verifyVer := ""
	if usedLayerA && incremented {
		verifyVer = selectedVer
	}
	fmt.Printf("SHELL_DIR=%s\nVERIFY_VER=%s\n", runtimeDir, verifyVer)
	return nil
}

func runStatus(args []string) error {
	fs := flag.NewFlagSet("status", flag.ExitOnError)
	userData := fs.String("user-data-dir", defaultUserDataDir(), "Zan User Data directory")
	_ = fs.Parse(args)

	paths := state.NewPaths(*userData)
	var st state.UpdateStatus
	if err := state.ReadJSON(paths.StatusFile, &st); err != nil {
		if errors.Is(err, os.ErrNotExist) {
			fmt.Println(`{"state":"idle"}`)
			return nil
		}
		return err
	}
	raw, err := json.MarshalIndent(st, "", "  ")
	if err != nil {
		return err
	}
	fmt.Println(string(raw))
	return nil
}

func runtimePlatform() string {
	switch runtime.GOOS {
	case "darwin":
		return "darwin-" + runtime.GOARCH
	case "windows":
		if runtime.GOARCH == "amd64" {
			return "win32-x64"
		}
		return "win32-" + runtime.GOARCH
	default:
		return runtime.GOOS + "-" + runtime.GOARCH
	}
}

func defaultUserDataDir() string {
	home, _ := os.UserHomeDir()
	switch runtime.GOOS {
	case "darwin":
		return filepath.Join(home, "Library", "Application Support", "Zan")
	case "windows":
		if local := os.Getenv("LOCALAPPDATA"); local != "" {
			return filepath.Join(local, "Zan", "User Data")
		}
		return filepath.Join(home, "AppData", "Local", "Zan", "User Data")
	default:
		return filepath.Join(home, ".config", "zan")
	}
}

func resolveBundleLocations(bundleDir, installRoot, versionFile string) (string, string, string) {
	exe, err := os.Executable()
	if err == nil {
		if resolved, err := filepath.EvalSymlinks(exe); err == nil {
			exe = resolved
		}
	}
	exeDir := filepath.Dir(exe)
	if runtime.GOOS == "darwin" {
		// Zan.app/Contents/MacOS/zan-updater -> Zan.app
		if bundleDir == "" && strings.HasSuffix(exeDir, filepath.Join("Contents", "MacOS")) {
			bundleDir = filepath.Dir(filepath.Dir(exeDir))
		}
		if installRoot == "" {
			installRoot = bundleDir
		}
		if versionFile == "" && bundleDir != "" {
			versionFile = filepath.Join(bundleDir, "Contents", "Resources", "zan-version.json")
		}
		return bundleDir, installRoot, versionFile
	}
	// Windows: INSTDIR\Application\zan-updater.exe (machine install) or legacy INSTDIR\app-<ver>\zan-updater.exe
	if bundleDir == "" {
		bundleDir = exeDir
	}
	if root, ok := platform.MachineAppLayoutRoot(bundleDir); ok {
		installRoot = root
		bundleDir = filepath.Join(root, platform.MachineAppDirName)
	} else if installRoot == "" {
		base := filepath.Base(bundleDir)
		if strings.HasPrefix(base, "app-") {
			installRoot = filepath.Dir(bundleDir)
		} else {
			installRoot = bundleDir
		}
	}
	if versionFile == "" {
		versionFile = filepath.Join(bundleDir, "zan-version.json")
	}
	return bundleDir, installRoot, versionFile
}
