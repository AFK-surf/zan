package state

import (
	"crypto/rand"
	"encoding/binary"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"time"
)

// BundleVersion is written into the packaged app bundle (zan-version.json) at build time.
type BundleVersion struct {
	Version       string `json:"version"`
	EngineVersion string `json:"engineVersion"`
	Platform      string `json:"platform"`
}

// ClientState persists anti-rollback watermarks, revoked keys, and rollout bucketing.
type ClientState struct {
	HighWaterVersion     string   `json:"highWaterVersion,omitempty"`
	HighWaterPublishedAt string   `json:"highWaterPublishedAt,omitempty"`
	RevokedKeyIds        []string `json:"revokedKeyIds,omitempty"`
	DeviceBucket         int      `json:"deviceBucket"`
	LastCheckAt          string   `json:"lastCheckAt,omitempty"`
}

// ShellActive tracks the active Layer A (~150 KB) shell overlay and crash-rollback state.
type ShellActive struct {
	Version       string `json:"version"`
	EngineVersion string `json:"engineVersion"`
	SHA256        string `json:"sha256"`
	PendingVerify bool   `json:"pendingVerify"`
	BootFailures  int    `json:"bootFailures"`
	InstalledAt   string `json:"installedAt"`
}

// PendingAppUpdate describes a staged, fully-verified Layer B update waiting for swap.
type PendingAppUpdate struct {
	Version          string `json:"version"`
	FromVersion      string `json:"fromVersion"`
	DeltaFromVersion string `json:"deltaFromVersion,omitempty"`
	EngineVersion    string `json:"engineVersion"`
	TreeSHA256       string `json:"treeSha256"`
	StagedPath        string   `json:"stagedPath"`
	InstallPath       string   `json:"installPath"`
	RunningBundlePath string   `json:"runningBundlePath,omitempty"`
	ExtraRunningPaths []string `json:"-"`
	Method            string   `json:"method"` // "delta", "full", or "installer"
	InstallerSHA256  string `json:"installerSha256,omitempty"`
	EnvelopePath     string `json:"envelopePath,omitempty"`
	DownloadedBytes  int64  `json:"downloadedBytes"`
	FullArchiveBytes int64  `json:"fullArchiveBytes"`
	ReadyAt          string `json:"readyAt"`
	Swapped          bool   `json:"swapped,omitempty"`
	// Resume: a machine Setup left Version half installed; this installer finishes it.
	Resume bool `json:"resume,omitempty"`
}

// UpdateStatus is written atomically for CLI inspection and the shell's update banner.
type UpdateStatus struct {
	State            string `json:"state"`
	CurrentVersion   string `json:"currentVersion"`
	BundleVersion    string `json:"bundleVersion"`
	AvailableVersion string `json:"availableVersion,omitempty"`
	Layer            string `json:"layer,omitempty"` // "shell", "delta", "full"
	DownloadedBytes  int64  `json:"downloadedBytes,omitempty"`
	FullArchiveBytes int64  `json:"fullArchiveBytes,omitempty"`
	TotalBytes       int64  `json:"totalBytes,omitempty"` // size of the download in progress ("downloading")
	CheckedAt        string `json:"checkedAt"`
	Message          string `json:"message,omitempty"`
}

// Paths groups all updater state directories under a Zan UserData directory.
type Paths struct {
	UserDataDir     string
	UpdatesDir      string
	StateFile       string
	PendingFile     string
	StatusFile      string
	CheckLockFile   string
	ApplyLockFile   string
	RelaunchLockFile string
	StagedDir       string
	ShellUpdatesDir string
	ShellVersions   string
	ShellActiveFile string
	ShellRuntimeDir string
}

// NewPaths builds canonical paths inside userDataDir.
func NewPaths(userDataDir string) Paths {
	updates := filepath.Join(userDataDir, "updates")
	shellUpd := filepath.Join(userDataDir, "shell-updates")
	return Paths{
		UserDataDir:     userDataDir,
		UpdatesDir:      updates,
		StateFile:       filepath.Join(updates, "state.json"),
		PendingFile:     filepath.Join(updates, "pending.json"),
		StatusFile:      filepath.Join(updates, "status.json"),
		CheckLockFile:   filepath.Join(updates, "check.lock"),
		ApplyLockFile:   filepath.Join(updates, "apply.lock"),
		RelaunchLockFile: filepath.Join(updates, "relaunch.lock"),
		StagedDir:       filepath.Join(updates, "staged"),
		ShellUpdatesDir: shellUpd,
		ShellVersions:   filepath.Join(shellUpd, "versions"),
		ShellActiveFile: filepath.Join(shellUpd, "active.json"),
		ShellRuntimeDir: filepath.Join(userDataDir, "shell-runtime"),
	}
}

// LoadClientState reads state.json or initializes a fresh state with a stable device bucket.
func LoadClientState(p Paths) (*ClientState, error) {
	var st ClientState
	err := ReadJSON(p.StateFile, &st)
	if err == nil {
		if st.DeviceBucket < 0 || st.DeviceBucket >= 100 {
			st.DeviceBucket = randomBucket()
		}
		return &st, nil
	}
	if !errors.Is(err, os.ErrNotExist) {
		return nil, err
	}
	return &ClientState{DeviceBucket: randomBucket()}, nil
}

func randomBucket() int {
	var b [4]byte
	if _, err := rand.Read(b[:]); err != nil {
		return int(time.Now().UnixNano() % 100)
	}
	return int(binary.LittleEndian.Uint32(b[:]) % 100)
}

// SamePath reports whether two filesystem paths refer to the same location after
// resolving symlinks (falling back to lexical Clean when a path does not yet exist).
// Empty paths never match.
func SamePath(a, b string) bool {
	if a == "" || b == "" {
		return false
	}
	norm := func(p string) string {
		if resolved, err := filepath.EvalSymlinks(p); err == nil {
			p = resolved
		} else {
			p = filepath.Clean(p)
		}
		if len(p) > 1 {
			p = strings.TrimRight(p, string(filepath.Separator))
		}
		return p
	}
	na, nb := norm(a), norm(b)
	if runtime.GOOS == "windows" {
		return strings.EqualFold(na, nb)
	}
	return na == nb
}

// ReadJSON decodes JSON from filePath.
func ReadJSON(filePath string, dst any) error {
	raw, err := os.ReadFile(filePath)
	if err != nil {
		return err
	}
	return json.Unmarshal(raw, dst)
}

// WriteJSONAtomic writes pretty JSON via temp file + fsync + atomic rename (0600).
func WriteJSONAtomic(filePath string, val any) error {
	raw, err := json.MarshalIndent(val, "", "  ")
	if err != nil {
		return err
	}
	raw = append(raw, '\n')
	return WriteFileAtomic(filePath, raw, 0o600)
}

// WriteFileAtomic writes bytes via sibling temp file + fsync + atomic rename.
func WriteFileAtomic(filePath string, data []byte, perm os.FileMode) error {
	dir := filepath.Dir(filePath)
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, ".tmp-*")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	cleanup := true
	defer func() {
		if cleanup {
			_ = os.Remove(tmpName)
		}
	}()

	if err := tmp.Chmod(perm); err != nil {
		_ = tmp.Close()
		return err
	}
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Sync(); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmpName, filePath); err != nil {
		return err
	}
	cleanup = false
	return nil
}

// WriteStatus atomically persists status.json and mirrors it into shell-runtime/update-status.json
// when shell-runtime exists so chrome://zan-shell.top-chrome/ can fetch it same-origin.
func WriteStatus(p Paths, st UpdateStatus) error {
	if st.CheckedAt == "" {
		st.CheckedAt = time.Now().UTC().Format(time.RFC3339)
	}
	if err := WriteJSONAtomic(p.StatusFile, st); err != nil {
		return err
	}
	if info, err := os.Stat(p.ShellRuntimeDir); err == nil && info.IsDir() {
		if err := WriteJSONAtomic(filepath.Join(p.ShellRuntimeDir, "update-status.json"), st); err != nil {
			return err
		}
	}
	return nil
}
