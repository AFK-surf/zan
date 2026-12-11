package tree

import (
	"archive/tar"
	"compress/gzip"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"runtime"
	"sort"
	"strings"
	"sync"
	"sync/atomic"
)

const (
	MaxShellArchiveBytes = 32 * 1024 * 1024
	MaxShellFileCount    = 512
)

// EntryType identifies canonical tree entry kinds.
type EntryType string

const (
	TypeDir     EntryType = "D"
	TypeFile    EntryType = "F"
	TypeSymlink EntryType = "L"
)

// Entry represents one deterministic filesystem node inside an app bundle.
type Entry struct {
	Path       string    `json:"path"`
	Type       EntryType `json:"type"`
	Executable bool      `json:"executable,omitempty"`
	Size       int64     `json:"size,omitempty"`
	SHA256     string    `json:"sha256,omitempty"`
	LinkTarget string    `json:"linkTarget,omitempty"`
}

// Snapshot holds the complete canonical listing and Merkle hash of a directory tree.
type Snapshot struct {
	Entries    []Entry
	ByPath     map[string]Entry
	TreeSHA256 string
}

// ScanOptions customizes canonical tree hashing across OS targets.
type ScanOptions struct {
	// IgnoreExecBit forces Executable=false on all regular files (required for win32-x64
	// because Windows NTFS / Go os.Lstat never exposes POSIX 0111 executable bits).
	IgnoreExecBit bool
	// macOS Chromium keeps a hard link to its main executable outside the bundle.
	// Only an installed delta source may have this alias; its bytes are hashed as usual.
	allowLinkedChromium bool
}

// IgnoreExecBitForPlatform returns true for Windows targets where POSIX exec bits do not exist.
func IgnoreExecBitForPlatform(plat string) bool {
	p := strings.ToLower(strings.TrimSpace(plat))
	return strings.HasPrefix(p, "win32") || strings.HasPrefix(p, "windows")
}

// ScanDir walks root using the host OS default exec-bit policy.
func ScanDir(root string) (*Snapshot, error) {
	return ScanDirWithOptions(root, ScanOptions{IgnoreExecBit: runtime.GOOS == "windows"})
}

// ScanDirForPlatform walks root using the canonical policy for target platform (e.g. "win32-x64", "darwin-arm64").
func ScanDirForPlatform(root, plat string) (*Snapshot, error) {
	return ScanDirWithOptions(root, ScanOptions{IgnoreExecBit: IgnoreExecBitForPlatform(plat)})
}

// ScanDirWithOptions walks root deterministically, enforcing all P1-7 & P0-2 invariants.
func ScanDirWithOptions(root string, opts ScanOptions) (*Snapshot, error) {
	info, err := os.Lstat(root)
	if err != nil {
		return nil, err
	}
	if !info.IsDir() {
		return nil, fmt.Errorf("%s is not a directory", root)
	}

	type hashJob struct {
		entryIdx int
		fullPath string
		linfo    os.FileInfo
	}
	var entries []Entry
	var hashJobs []hashJob
	seenLower := make(map[string]string)

	err = filepath.WalkDir(root, func(full string, d fs.DirEntry, walkErr error) error {
		if walkErr != nil {
			return walkErr
		}
		if full == root {
			return nil
		}
		relOS, err := filepath.Rel(root, full)
		if err != nil {
			return err
		}
		rel := filepath.ToSlash(relOS)
		if err := ValidateRelPath(rel); err != nil {
			return err
		}
		lower := strings.ToLower(rel)
		if prev, exists := seenLower[lower]; exists {
			return fmt.Errorf("case-insensitive path collision: %q vs %q", prev, rel)
		}
		seenLower[lower] = rel

		linfo, err := os.Lstat(full)
		if err != nil {
			return err
		}
		mode := linfo.Mode()
		switch {
		case mode.IsDir():
			entries = append(entries, Entry{Path: rel, Type: TypeDir})
		case mode&os.ModeSymlink != 0:
			target, err := os.Readlink(full)
			if err != nil {
				return err
			}
			normTarget := NormalizeReadlinkTarget(target, runtime.GOOS)
			if err := ValidateSymlinkTarget(rel, normTarget); err != nil {
				return err
			}
			entries = append(entries, Entry{
				Path:       rel,
				Type:       TypeSymlink,
				LinkTarget: normTarget,
			})
		case mode.IsRegular():
			if !opts.allowLinkedChromium || rel != "Contents/MacOS/Chromium" {
				if err := checkNoHardlink(linfo, rel); err != nil {
					return err
				}
			}
			execBit := !opts.IgnoreExecBit && (mode&0o111 != 0)
			hashJobs = append(hashJobs, hashJob{entryIdx: len(entries), fullPath: full, linfo: linfo})
			entries = append(entries, Entry{
				Path:       rel,
				Type:       TypeFile,
				Executable: execBit,
			})
		default:
			return fmt.Errorf("unsupported non-regular filesystem entry %q (mode %s)", rel, mode.String())
		}
		return nil
	})
	if err != nil {
		return nil, err
	}

	if len(hashJobs) > 0 {
		workers := runtime.GOMAXPROCS(0)
		if workers > 8 {
			workers = 8
		}
		if workers < 1 {
			workers = 1
		}
		if workers > len(hashJobs) {
			workers = len(hashJobs)
		}
		var (
			nextIdx  atomic.Int64
			firstErr error
			errOnce  sync.Once
			failed   atomic.Bool
			wg       sync.WaitGroup
		)
		for w := 0; w < workers; w++ {
			wg.Add(1)
			go func() {
				defer wg.Done()
				buf := make([]byte, 256*1024)
				for !failed.Load() {
					i := int(nextIdx.Add(1) - 1)
					if i >= len(hashJobs) {
						return
					}
					job := hashJobs[i]
					digest, size, hErr := hashFileVerifiedBuf(job.fullPath, job.linfo, buf)
					if hErr != nil {
						failed.Store(true)
						errOnce.Do(func() { firstErr = hErr })
						return
					}
					entries[job.entryIdx].Size = size
					entries[job.entryIdx].SHA256 = digest
				}
			}()
		}
		wg.Wait()
		if firstErr != nil {
			return nil, firstErr
		}
	}

	sort.Slice(entries, func(i, j int) bool {
		return entries[i].Path < entries[j].Path
	})

	byPath := make(map[string]Entry, len(entries))
	h := sha256.New()
	for _, e := range entries {
		byPath[e.Path] = e
		switch e.Type {
		case TypeDir:
			fmt.Fprintf(h, "D\t%d:%s\n", len(e.Path), e.Path)
		case TypeSymlink:
			fmt.Fprintf(h, "L\t%d:%s\t%d:%s\n", len(e.Path), e.Path, len(e.LinkTarget), e.LinkTarget)
		case TypeFile:
			execBit := "0"
			if e.Executable {
				execBit = "1"
			}
			fmt.Fprintf(h, "F\t%d:%s\t%s\t%d\t%s\n", len(e.Path), e.Path, execBit, e.Size, e.SHA256)
		}
	}

	return &Snapshot{
		Entries:    entries,
		ByPath:     byPath,
		TreeSHA256: hex.EncodeToString(h.Sum(nil)),
	}, nil
}

// HashDir returns the canonical treeSha256 for root using host defaults.
func HashDir(root string) (string, error) {
	snap, err := ScanDir(root)
	if err != nil {
		return "", err
	}
	return snap.TreeSHA256, nil
}

// HashDirForPlatform returns the canonical treeSha256 for root matching target platform.
func HashDirForPlatform(root, plat string) (string, error) {
	snap, err := ScanDirForPlatform(root, plat)
	if err != nil {
		return "", err
	}
	return snap.TreeSHA256, nil
}

// HashInstalledDeltaBase uses the same canonical digest as release and staging checks.
func HashInstalledDeltaBase(root, plat string) (string, error) {
	snap, err := ScanDirWithOptions(root, ScanOptions{
		IgnoreExecBit:       IgnoreExecBitForPlatform(plat),
		allowLinkedChromium: plat == "darwin-arm64",
	})
	if err != nil {
		return "", err
	}
	return snap.TreeSHA256, nil
}

// HashFile computes the streaming SHA-256 hex digest and byte length of a file.
func HashFile(filePath string) (string, int64, error) {
	return hashFileVerifiedBuf(filePath, nil, nil)
}

func hashFileVerifiedBuf(filePath string, expected os.FileInfo, buf []byte) (string, int64, error) {
	f, err := os.Open(filePath)
	if err != nil {
		return "", 0, err
	}
	defer f.Close()
	if expected != nil {
		st, err := f.Stat()
		if err != nil {
			return "", 0, err
		}
		if !os.SameFile(expected, st) {
			return "", 0, fmt.Errorf("file changed during scan: %s", filePath)
		}
	}
	h := sha256.New()
	// Wrap *os.File as plain io.Reader so io.CopyBuffer uses buf instead of *os.File.WriteTo (Go 1.22+).
	n, err := io.CopyBuffer(h, struct{ io.Reader }{f}, buf)
	if err != nil {
		return "", 0, err
	}
	return hex.EncodeToString(h.Sum(nil)), n, nil
}

// ValidateRelPath rejects absolute paths, empty segments, backslashes, control chars,
// colons/ADS/drive letters, Windows reserved device names, and "..".
func ValidateRelPath(rel string) error {
	if rel == "" || strings.HasPrefix(rel, "/") || strings.ContainsAny(rel, "\\:\r\n\t\x00") {
		return fmt.Errorf("invalid relative path %q", rel)
	}
	for _, r := range rel {
		if r < 0x20 {
			return fmt.Errorf("control character in path %q", rel)
		}
	}
	for _, seg := range strings.Split(rel, "/") {
		if seg == "" || seg == "." || seg == ".." {
			return fmt.Errorf("unsafe path segment in %q", rel)
		}
		if isWindowsReservedName(seg) {
			return fmt.Errorf("reserved Windows device name in %q", rel)
		}
	}
	return nil
}

func isWindowsReservedName(seg string) bool {
	base := seg
	if dot := strings.IndexByte(base, '.'); dot >= 0 {
		base = base[:dot]
	}
	switch strings.ToUpper(strings.TrimRight(base, " ")) {
	case "CON", "PRN", "AUX", "NUL",
		"COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
		"COM¹", "COM²", "COM³",
		"LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
		"LPT¹", "LPT²", "LPT³":
		return true
	}
	return false
}

// NormalizeReadlinkTarget converts native Windows backslash separators returned
// by os.Readlink into canonical '/' before ValidateSymlinkTarget runs, while
// preserving raw targets on Unix so literal backslashes stay rejected there.
// Drive letters (C:\...), rooted paths (\...), UNC (\\server\...), and ".."
// still fail ValidateSymlinkTarget after normalization.
func NormalizeReadlinkTarget(rawTarget, goos string) string {
	if goos == "windows" {
		return strings.ReplaceAll(rawTarget, "\\", "/")
	}
	return rawTarget
}

// ValidateSymlinkTarget ensures symlinks are relative, never contain ".." segments,
// colons/control chars, and resolve strictly within the bundle root.
func ValidateSymlinkTarget(linkRelPath, rawTarget string) error {
	if rawTarget == "" || strings.HasPrefix(rawTarget, "/") || strings.ContainsAny(rawTarget, "\\:\r\n\t\x00") {
		return fmt.Errorf("unsafe symlink %q -> %q", linkRelPath, rawTarget)
	}
	for _, r := range rawTarget {
		if r < 0x20 {
			return fmt.Errorf("control character in symlink target %q -> %q", linkRelPath, rawTarget)
		}
	}
	for _, seg := range strings.Split(rawTarget, "/") {
		if seg == ".." || seg == "" || isWindowsReservedName(seg) {
			return fmt.Errorf("disallowed symlink target %q -> %q", linkRelPath, rawTarget)
		}
	}
	resolved := path.Clean(path.Join(path.Dir(linkRelPath), rawTarget))
	if resolved == "." || resolved == ".." || strings.HasPrefix(resolved, "../") || strings.HasPrefix(resolved, "/") {
		return fmt.Errorf("symlink %q -> %q escapes root", linkRelPath, rawTarget)
	}
	return nil
}

// PackShellTarGz creates a deterministic tar.gz archive of a shell/public directory.
// Only regular files and directories are allowed (no symlinks).
func PackShellTarGz(shellDir, outPath string) (string, int64, error) {
	snap, err := ScanDir(shellDir)
	if err != nil {
		return "", 0, err
	}
	if _, ok := snap.ByPath["index.html"]; !ok {
		return "", 0, fmt.Errorf("shell directory %s missing index.html", shellDir)
	}
	var totalBytes int64
	fileCount := 0
	for _, e := range snap.Entries {
		if e.Type == TypeSymlink {
			return "", 0, fmt.Errorf("symlinks not allowed in shell bundle: %s", e.Path)
		}
		if e.Type == TypeFile {
			fileCount++
			totalBytes += e.Size
		}
	}
	if fileCount > MaxShellFileCount || totalBytes > MaxShellArchiveBytes {
		return "", 0, fmt.Errorf("shell bundle exceeds safety bounds (%d files, %d bytes)", fileCount, totalBytes)
	}

	tmpPath := outPath + ".tmp"
	f, err := os.OpenFile(tmpPath, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o644)
	if err != nil {
		return "", 0, err
	}
	cleanup := true
	defer func() {
		f.Close()
		if cleanup {
			_ = os.Remove(tmpPath)
		}
	}()

	h := sha256.New()
	mw := io.MultiWriter(f, h)
	gz, err := gzip.NewWriterLevel(mw, gzip.BestCompression)
	if err != nil {
		return "", 0, err
	}
	tw := tar.NewWriter(gz)

	for _, e := range snap.Entries {
		if e.Type == TypeDir {
			if err := tw.WriteHeader(&tar.Header{
				Name:     e.Path + "/",
				Mode:     0o755,
				Typeflag: tar.TypeDir,
			}); err != nil {
				return "", 0, err
			}
			continue
		}
		srcPath := filepath.Join(shellDir, filepath.FromSlash(e.Path))
		if err := tw.WriteHeader(&tar.Header{
			Name:     e.Path,
			Mode:     0o644,
			Size:     e.Size,
			Typeflag: tar.TypeReg,
		}); err != nil {
			return "", 0, err
		}
		sf, err := os.Open(srcPath)
		if err != nil {
			return "", 0, err
		}
		_, copyErr := io.Copy(tw, sf)
		sf.Close()
		if copyErr != nil {
			return "", 0, copyErr
		}
	}
	if err := tw.Close(); err != nil {
		return "", 0, err
	}
	if err := gz.Close(); err != nil {
		return "", 0, err
	}
	st, err := f.Stat()
	if err != nil {
		return "", 0, err
	}
	if err := f.Sync(); err != nil {
		return "", 0, err
	}
	if err := f.Close(); err != nil {
		return "", 0, err
	}
	if err := os.Rename(tmpPath, outPath); err != nil {
		return "", 0, err
	}
	cleanup = false
	return hex.EncodeToString(h.Sum(nil)), st.Size(), nil
}

// ExtractShellTarGz safely unpacks a verified Layer A shell archive into dstDir,
// enforcing regular-file-only, anti-traversal, case-collision, file count, and size caps.
func ExtractShellTarGz(tarGzPath, dstDir string) error {
	f, err := os.Open(tarGzPath)
	if err != nil {
		return err
	}
	defer f.Close()

	gz, err := gzip.NewReader(f)
	if err != nil {
		return err
	}
	defer gz.Close()

	tr := tar.NewReader(gz)
	if err := os.MkdirAll(dstDir, 0o700); err != nil {
		return err
	}

	seenLower := make(map[string]string)
	var totalBytes int64
	fileCount := 0
	hasIndex := false

	for {
		hdr, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return err
		}
		cleanName := strings.TrimSuffix(strings.TrimPrefix(hdr.Name, "./"), "/")
		if cleanName == "" || cleanName == "." {
			continue
		}
		if err := ValidateRelPath(cleanName); err != nil {
			return err
		}
		lower := strings.ToLower(cleanName)
		if prev, exists := seenLower[lower]; exists && prev != cleanName {
			return fmt.Errorf("case-insensitive path collision in shell archive: %q vs %q", prev, cleanName)
		}
		seenLower[lower] = cleanName

		target := filepath.Join(dstDir, filepath.FromSlash(cleanName))
		switch hdr.Typeflag {
		case tar.TypeDir:
			if err := os.MkdirAll(target, 0o700); err != nil {
				return err
			}
		case tar.TypeReg, tar.TypeRegA:
			fileCount++
			if fileCount > MaxShellFileCount {
				return fmt.Errorf("shell archive exceeds file count limit (%d)", MaxShellFileCount)
			}
			if hdr.Size < 0 || totalBytes+hdr.Size > MaxShellArchiveBytes {
				return fmt.Errorf("shell archive exceeds size limit (%d bytes)", MaxShellArchiveBytes)
			}
			if err := os.MkdirAll(filepath.Dir(target), 0o700); err != nil {
				return err
			}
			out, err := os.OpenFile(target, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o600)
			if err != nil {
				return err
			}
			limited := io.LimitReader(tr, MaxShellArchiveBytes-totalBytes+1)
			n, copyErr := io.Copy(out, limited)
			closeErr := out.Close()
			if copyErr != nil {
				return copyErr
			}
			if closeErr != nil {
				return closeErr
			}
			totalBytes += n
			if totalBytes > MaxShellArchiveBytes {
				return fmt.Errorf("shell archive uncompressed payload exceeds limit")
			}
			if cleanName == "index.html" {
				hasIndex = true
			}
		default:
			return fmt.Errorf("disallowed tar entry type %q for %q in shell archive", string(hdr.Typeflag), cleanName)
		}
	}
	if !hasIndex {
		return fmt.Errorf("shell archive missing index.html")
	}
	return nil
}
