package platform

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/state"
)

const shaA = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
const shaB = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"

func TestClassifyMachineApplyRows(t *testing.T) {
	for _, tc := range []struct {
		name   string
		st     MachineInstallState
		cand   string
		wm     string
		action MachineApplyAction
		row    string
	}{
		{"receipt: Setup finished after its caller gave up", MachineInstallState{Committed: "0.4.7", Tree: "0.4.7"}, "0.4.7", "0.4.6", MachineApplyReceipt, "receipt"},
		{"replay: installed and already recorded", MachineInstallState{Committed: "0.4.7", Tree: "0.4.7"}, "0.4.7", "0.4.7", MachineApplyRefuse, "replay"},
		{"candidate: plain upgrade", MachineInstallState{Committed: "0.4.6", Tree: "0.4.6"}, "0.4.7", "0.4.6", MachineApplyRunSetup, "candidate"},
		{"candidate: over a stale half install of an older version", MachineInstallState{Committed: "0.4.6", Tree: "0.4.6-1", Staging: true, StagingVersion: "0.4.6-1"}, "0.4.7", "", MachineApplyRunSetup, "candidate"},
		{"conflict: another installer's staging of the candidate before its swap", MachineInstallState{Committed: "0.4.6", Tree: "0.4.6", Staging: true, StagingVersion: "0.4.7", StagingSHA256: shaB}, "0.4.7", "", MachineApplyRefuse, "conflict"},
		{"candidate: an older installer's staging left behind", MachineInstallState{Committed: "0.4.6", Tree: "0.4.6", Staging: true, StagingVersion: "0.4.6", StagingSHA256: shaB}, "0.4.7", "", MachineApplyRunSetup, "candidate"},
		{"candidate: NSIS staging of the candidate (no SHA)", MachineInstallState{Committed: "0.4.6", Tree: "0.4.6", Staging: true, StagingVersion: "0.4.7"}, "0.4.7", "", MachineApplyRunSetup, "candidate"},
		{"resume: half install of this very installer", MachineInstallState{Committed: "0.4.6", Tree: "0.4.7", Staging: true, StagingVersion: "0.4.7", StagingSHA256: shaA}, "0.4.7", "0.4.6", MachineApplyRunSetup, "resume"},
		{"resume: interrupted after the marker commit", MachineInstallState{Committed: "0.4.7", Tree: "0.4.7", Staging: true, StagingVersion: "0.4.7", StagingSHA256: shaA}, "0.4.7", "0.4.6", MachineApplyRunSetup, "resume"},
		{"resume: half install by an installer that records no SHA (NSIS)", MachineInstallState{Committed: "0.4.6", Tree: "0.4.7", Staging: true, StagingVersion: "0.4.7"}, "0.4.7", "", MachineApplyRunSetup, "resume"},
		{"conflict: installed 6, tree 8 half installed, candidate 7", MachineInstallState{Committed: "0.4.6", Tree: "0.4.8", Staging: true, StagingVersion: "0.4.8", StagingSHA256: shaB}, "0.4.7", "0.4.6", MachineApplyRefuse, "conflict"},
		{"conflict: half install of the same version by another installer", MachineInstallState{Committed: "0.4.6", Tree: "0.4.7", Staging: true, StagingVersion: "0.4.7", StagingSHA256: shaB}, "0.4.7", "", MachineApplyRefuse, "conflict"},
		{"conflict: a tree of the version nobody claims", MachineInstallState{Committed: "0.4.6", Tree: "0.4.7"}, "0.4.7", "", MachineApplyRefuse, "conflict"},
		{"conflict: committed downgrade", MachineInstallState{Committed: "0.4.8", Tree: "0.4.8"}, "0.4.7", "", MachineApplyRefuse, "conflict"},
		{"missing: tree gone, candidate above watermark", MachineInstallState{Committed: "0.4.6"}, "0.4.7", "0.4.6", MachineApplyRunSetup, "missing"},
		{"missing: tree gone, candidate not above watermark", MachineInstallState{Committed: "0.4.6"}, "0.4.6", "0.4.6", MachineApplyRefuse, "missing"},
		{"conflict: tree gone, committed newer than candidate", MachineInstallState{Committed: "0.4.8"}, "0.4.7", "", MachineApplyRefuse, "conflict"},
		{"missing: program gone from a finished, unrecorded install", MachineInstallState{Committed: "0.4.7", Tree: "0.4.7"}, "0.4.7", "0.4.6", MachineApplyRunSetup, "missing"},
		{"conflict: program gone from a newer half install", MachineInstallState{Committed: "0.4.6", Tree: "0.4.8"}, "0.4.7", "0.4.6", MachineApplyRefuse, "conflict"},
		{"conflict: program gone under another installer's half install (rotation cut)", MachineInstallState{Committed: "0.4.6", Tree: "0.4.7", Staging: true, StagingVersion: "0.4.7", StagingSHA256: shaB}, "0.4.7", "0.4.6", MachineApplyRefuse, "conflict"},
		{"conflict: chrome.exe gone under a finished 7 with another installer's staging", MachineInstallState{Committed: "0.4.7", Tree: "0.4.7", Staging: true, StagingVersion: "0.4.7", StagingSHA256: shaB}, "0.4.7", "0.4.6", MachineApplyRefuse, "conflict"},
		{"conflict: program gone from a tree nobody claims", MachineInstallState{Committed: "0.4.6", Tree: "0.4.7"}, "0.4.7", "0.4.6", MachineApplyRefuse, "conflict"},
		{"conflict: tree gone while a newer version is being installed", MachineInstallState{Committed: "0.4.6", Staging: true, StagingVersion: "0.4.8", StagingSHA256: shaB}, "0.4.7", "0.4.6", MachineApplyRefuse, "conflict"},
		{"missing: program gone during this installer's own resume", MachineInstallState{Committed: "0.4.6", Tree: "0.4.7", Staging: true, StagingVersion: "0.4.7", StagingSHA256: shaA}, "0.4.7", "0.4.6", MachineApplyRunSetup, "missing"},
		{"conflict: no staging over a tree of the candidate (6/7)", MachineInstallState{Committed: "0.4.6", Tree: "0.4.7"}, "0.4.7", "0.4.6", MachineApplyRefuse, "conflict"},
		{"conflict: finished 7 with another installer's staging (7/7)", MachineInstallState{Committed: "0.4.7", Tree: "0.4.7", Staging: true, StagingVersion: "0.4.7", StagingSHA256: shaB}, "0.4.7", "0.4.6", MachineApplyRefuse, "conflict"},
	} {
		st := tc.st
		st.Intact = st.Tree != "" && !strings.Contains(tc.name, "gone")
		action, row, err := ClassifyMachineApply(st, tc.cand, strings.ToUpper(shaA), tc.wm)
		if action != tc.action || row != tc.row || (action == MachineApplyRefuse) != (err != nil) {
			t.Errorf("%s: got %v/%s (%v), want %v/%s", tc.name, action, row, err, tc.action, tc.row)
		}
	}
}

func TestReadMachineInstallState(t *testing.T) {
	root := makeFakeMachineInstallRoot(t, "0.4.6")
	if st := ReadMachineInstallState(root); !st.Complete("0.4.6") {
		t.Fatalf("finished install reads as %+v", st)
	}
	if err := os.WriteFile(filepath.Join(root, MachineStagingMarkerFile), []byte("\xef\xbb\xbfzan=0.4.7\r\n"+MachineLayoutMarkerLine+"\r\nsha256="+strings.ToUpper(shaA)+"\r\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	st := ReadMachineInstallState(root)
	if !st.Staging || st.StagingVersion != "0.4.7" || st.StagingSHA256 != shaA || st.Complete("0.4.6") {
		t.Fatalf("staging reads as %+v", st)
	}
	if err := os.WriteFile(filepath.Join(root, ".zan-installed"), []byte("zan=0.4.6\r\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if st := ReadMachineInstallState(root); st.Committed != "" {
		t.Fatalf("a marker without the machine layout line counts as committed: %+v", st)
	}
}

// machineApplyFixture runs RunMachineApply for candidate 0.4.7 against root.
type machineApplyFixture struct {
	t        *testing.T
	root     string
	envPath  string
	candPath string
	wmPath   string
	candSHA  string
	cfg      MachineApplyConfig
	execs    int
}

func newMachineApplyFixture(t *testing.T, installed string) *machineApplyFixture {
	t.Helper()
	f := &machineApplyFixture{t: t, root: makeFakeMachineInstallRoot(t, installed)}
	payload := []byte("signed-zan-setup-0.4.7-bytes")
	rawEnv, pinned, candSHA := makeTestSignedEnvelope(t, "0.4.7", payload, false)
	f.candSHA = candSHA
	dir := t.TempDir()
	f.envPath, f.candPath, f.wmPath = filepath.Join(dir, "latest.json"), filepath.Join(dir, "Zan-Setup.exe"), filepath.Join(dir, "watermark.json")
	if err := os.WriteFile(f.envPath, rawEnv, 0o600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(f.candPath, payload, 0o600); err != nil {
		t.Fatal(err)
	}
	f.cfg = MachineApplyConfig{
		InstallRoot: f.root, WatermarkPath: f.wmPath, EnvelopePath: f.envPath, CandidateInstallerPath: f.candPath,
		PinnedKeys: pinned, IsAdmin: func() bool { return true },
		ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
		CreatePrivateDir: func() (string, error) { return t.TempDir(), nil },
		Sleep:            func(time.Duration) {},
		ExecSetup: func(string, []string) (int, error) {
			f.execs++
			fakeSetupCommits(t, f.root, "0.4.7")
			return 0, nil
		},
	}
	return f
}

func (f *machineApplyFixture) watermark() string {
	var wm MachineWatermark
	if err := state.ReadJSON(f.wmPath, &wm); err != nil {
		return ""
	}
	return wm.HighWaterVersion
}

func (f *machineApplyFixture) writeStaging(ver, sha string) {
	body := "zan=" + ver + "\r\n" + MachineLayoutMarkerLine + "\r\n"
	if sha != "" {
		body += "sha256=" + sha + "\r\n"
	}
	if err := os.WriteFile(filepath.Join(f.root, MachineStagingMarkerFile), []byte(body), 0o644); err != nil {
		f.t.Fatal(err)
	}
}

func (f *machineApplyFixture) writeTree(ver string) {
	if err := os.WriteFile(filepath.Join(f.root, MachineAppDirName, "zan-version.json"), []byte(`{"version":"`+ver+`"}`), 0o644); err != nil {
		f.t.Fatal(err)
	}
}

func TestRunMachineApplyRows(t *testing.T) {
	t.Run("receipt records the watermark without Setup", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.7")
		if code, err := RunMachineApply(f.cfg); code != 0 || err != nil || f.execs != 0 || f.watermark() != "0.4.7" {
			t.Fatalf("code=%d err=%v execs=%d watermark=%q", code, err, f.execs, f.watermark())
		}
	})
	t.Run("resume reruns the same installer over its half install", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.6")
		f.writeTree("0.4.7")
		f.writeStaging("0.4.7", f.candSHA)
		if code, err := RunMachineApply(f.cfg); code != 0 || err != nil || f.execs != 1 || f.watermark() != "0.4.7" {
			t.Fatalf("code=%d err=%v execs=%d watermark=%q", code, err, f.execs, f.watermark())
		}
	})
	t.Run("conflict: 6 committed, 8 half installed, candidate 7", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.6")
		f.writeTree("0.4.8")
		f.writeStaging("0.4.8", shaB)
		code, err := RunMachineApply(f.cfg)
		if code != MachineConflictExitCode || !errors.Is(err, ErrMachineInstallConflict) || f.execs != 0 || f.watermark() != "" {
			t.Fatalf("code=%d err=%v execs=%d watermark=%q", code, err, f.execs, f.watermark())
		}
	})
	t.Run("conflict: same version half installed by another installer", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.6")
		f.writeTree("0.4.7")
		f.writeStaging("0.4.7", shaB)
		if code, _ := RunMachineApply(f.cfg); code != MachineConflictExitCode || f.execs != 0 {
			t.Fatalf("code=%d execs=%d", code, f.execs)
		}
	})
	t.Run("missing tree runs Setup", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.6")
		if err := os.Remove(filepath.Join(f.root, MachineAppDirName, "zan-version.json")); err != nil {
			t.Fatal(err)
		}
		if code, err := RunMachineApply(f.cfg); code != 0 || err != nil || f.execs != 1 || f.watermark() != "0.4.7" {
			t.Fatalf("code=%d err=%v execs=%d watermark=%q", code, err, f.execs, f.watermark())
		}
	})
	t.Run("installer lock busy before Setup", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.6")
		f.cfg.TryInstallLock = func() (func(), bool, error) { return nil, false, nil }
		code, err := RunMachineApply(f.cfg)
		if code != 4 || !errors.Is(err, ErrMachineUpdateBusy) || f.execs != 0 {
			t.Fatalf("code=%d err=%v execs=%d", code, err, f.execs)
		}
	})
	t.Run("a brief hold of the installer lock after Setup is waited out", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.6")
		calls, slept := 0, 0
		f.cfg.Sleep = func(time.Duration) { slept++ }
		f.cfg.TryInstallLock = func() (func(), bool, error) {
			calls++
			if calls == 2 || calls == 3 {
				return nil, false, nil
			}
			return func() {}, true, nil
		}
		if code, err := RunMachineApply(f.cfg); code != 0 || err != nil || slept != 2 || f.watermark() != "0.4.7" {
			t.Fatalf("code=%d err=%v slept=%d watermark=%q", code, err, slept, f.watermark())
		}
	})
	t.Run("installer lock busy after Setup keeps the watermark for a retry", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.6")
		calls, held := 0, false
		f.cfg.TryInstallLock = func() (func(), bool, error) {
			calls++
			if calls > 1 {
				return nil, false, nil
			}
			held = true
			return func() { held = false }, true, nil
		}
		exec := f.cfg.ExecSetup
		f.cfg.ExecSetup = func(p string, a []string) (int, error) {
			if held {
				t.Error("machine-apply held the installer lock while Setup ran")
			}
			return exec(p, a)
		}
		code, err := RunMachineApply(f.cfg)
		if code != 4 || f.execs != 1 || f.watermark() != "" {
			t.Fatalf("code=%d err=%v execs=%d watermark=%q", code, err, f.execs, f.watermark())
		}
		f.cfg.TryInstallLock = nil
		if code, err := RunMachineApply(f.cfg); code != 0 || err != nil || f.execs != 1 || f.watermark() != "0.4.7" {
			t.Fatalf("retry: code=%d err=%v execs=%d watermark=%q", code, err, f.execs, f.watermark())
		}
	})
	t.Run("the last check and the watermark write share one hold of the installer lock", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.6")
		held := false
		f.cfg.TryInstallLock = func() (func(), bool, error) {
			held = true
			return func() { held = false }, true, nil
		}
		f.cfg.WriteWatermarkFile = func(p string, data []byte) error {
			if !held {
				t.Error("watermark written outside the installer lock")
			}
			return plainWriteWM(p, data)
		}
		if code, err := RunMachineApply(f.cfg); code != 0 || err != nil || f.watermark() != "0.4.7" {
			t.Fatalf("code=%d err=%v watermark=%q", code, err, f.watermark())
		}
	})
	t.Run("a finished install missing chrome.exe is repaired by Setup, not recorded", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.7")
		chrome := filepath.Join(f.root, MachineAppDirName, "chrome.exe")
		if err := os.Remove(chrome); err != nil {
			t.Fatal(err)
		}
		f.cfg.ExecSetup = func(string, []string) (int, error) {
			f.execs++
			fakeSetupCommits(t, f.root, "0.4.7")
			return 0, os.WriteFile(chrome, []byte("chrome"), 0o755)
		}
		if code, err := RunMachineApply(f.cfg); code != 0 || err != nil || f.execs != 1 || f.watermark() != "0.4.7" {
			t.Fatalf("code=%d err=%v execs=%d watermark=%q", code, err, f.execs, f.watermark())
		}
		if err := os.Remove(chrome); err != nil {
			t.Fatal(err)
		}
		f.cfg.ExecSetup = func(string, []string) (int, error) { f.execs++; return 0, nil }
		// Recorded 0.4.7 without chrome.exe: Setup is not run again for a recorded version.
		if code, _ := RunMachineApply(f.cfg); code == 0 || f.execs != 1 {
			t.Fatalf("recorded broken install: code=%d execs=%d", code, f.execs)
		}
	})
	t.Run("a Setup run by hand right after ours is not recorded as ours", func(t *testing.T) {
		f := newMachineApplyFixture(t, "0.4.6")
		f.cfg.ExecSetup = func(string, []string) (int, error) {
			f.execs++
			fakeSetupCommits(t, f.root, "0.4.7")
			fakeSetupCommits(t, f.root, "0.4.6") // someone reinstalled 0.4.6 between exit and record
			return 0, nil
		}
		if code, err := RunMachineApply(f.cfg); code == 0 || err == nil || f.watermark() != "" {
			t.Fatalf("code=%d err=%v watermark=%q", code, err, f.watermark())
		}
	})
}

func TestClassifyMachineApplySemverLeadingVNormalization(t *testing.T) {
	for _, v := range []string{"v0.4.7", "0.4.7", "0.4.8"} {
		st := MachineInstallState{Committed: "0.4.6", Tree: v, Staging: true, StagingVersion: v, StagingSHA256: shaB, Intact: true}
		action, row, err := ClassifyMachineApply(st, "0.4.7", shaA, "0.4.6")
		if action != MachineApplyRefuse || row != "conflict" || err == nil {
			t.Fatalf("version %q with different SHA: got %v/%s (%v), want refuse/conflict", v, action, row, err)
		}
	}
	stSame := MachineInstallState{Committed: "0.4.6", Tree: "v0.4.7", Staging: true, StagingVersion: "v0.4.7", StagingSHA256: shaA, Intact: true}
	if action, row, err := ClassifyMachineApply(stSame, "0.4.7", shaA, "0.4.6"); action != MachineApplyRunSetup || row != "resume" || err != nil {
		t.Fatalf("v0.4.7 resume with same SHA: got %v/%s (%v), want run/resume", action, row, err)
	}
}

func TestMachineInstallUTF8BOMConsistency(t *testing.T) {
	f := newMachineApplyFixture(t, "0.4.7")
	p := filepath.Join(f.root, MachineAppDirName, "zan-version.json")
	raw, err := os.ReadFile(p)
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(p, append([]byte{0xef, 0xbb, 0xbf}, raw...), 0o644); err != nil {
		t.Fatal(err)
	}
	if !ReadMachineInstallState(f.root).Complete("0.4.7") {
		t.Fatal("ReadMachineInstallState.Complete(0.4.7) = false with UTF-8 BOM, want true")
	}
	if err := CheckMachineInstallComplete(f.root, "0.4.7"); err != nil {
		t.Fatalf("CheckMachineInstallComplete(0.4.7) failed with UTF-8 BOM: %v", err)
	}
}
