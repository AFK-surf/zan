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
	"sort"
	"strings"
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

// ScanDir walks root deterministically, enforcing all P1-7 invariants:
//   - UTF-8 byte-ordered POSIX relative paths
//   - Only directories, regular files, and safe relative symlinks staying within root
//   - Hardlink rejection on Unix (nlink > 1)
//   - Case-insensitive path collision rejection
//   - Ignores mtime and xattrs; hashes exec bit + content SHA-256 for files
func ScanDir(root string) (*Snapshot, error) {
	info, err := os.Lstat(root)
	if err != nil {
		return nil, err
	}
	if !info.IsDir() {
		return nil, fmt.Errorf("%s is not a directory", root)
	}

	var entries []Entry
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
			if err := ValidateSymlinkTarget(rel, target); err != nil {
				return err
			}
			entries = append(entries, Entry{
				Path:       rel,
				Type:       TypeSymlink,
				LinkTarget: filepath.ToSlash(target),
			})
		case mode.IsRegular():
			if err := checkNoHardlink(linfo, rel); err != nil {
				return err
			}
			digest, size, err := HashFile(full)
			if err != nil {
				return err
			}
			entries = append(entries, Entry{
				Path:       rel,
				Type:       TypeFile,
				Executable: mode&0o111 != 0,
				Size:       size,
				SHA256:     digest,
			})
		default:
			return fmt.Errorf("unsupported non-regular filesystem entry %q (mode %s)", rel, mode.String())
		}
		return nil
	})
	if err != nil {
		return nil, err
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
			fmt.Fprintf(h, "D\t%s\n", e.Path)
		case TypeSymlink:
			fmt.Fprintf(h, "L\t%s\t%s\n", e.Path, e.LinkTarget)
		case TypeFile:
			execBit := "0"
			if e.Executable {
				execBit = "1"
			}
			fmt.Fprintf(h, "F\t%s\t%s\t%d\t%s\n", e.Path, execBit, e.Size, e.SHA256)
		}
	}

	return &Snapshot{
		Entries:    entries,
		ByPath:     byPath,
		TreeSHA256: hex.EncodeToString(h.Sum(nil)),
	}, nil
}

// HashDir returns the canonical treeSha256 for root.
func HashDir(root string) (string, error) {
	snap, err := ScanDir(root)
	if err != nil {
		return "", err
	}
	return snap.TreeSHA256, nil
}

// HashFile computes the streaming SHA-256 hex digest and byte length of a file.
func HashFile(filePath string) (string, int64, error) {
	f, err := os.Open(filePath)
	if err != nil {
		return "", 0, err
	}
	defer f.Close()
	h := sha256.New()
	n, err := io.Copy(h, f)
	if err != nil {
		return "", 0, err
	}
	return hex.EncodeToString(h.Sum(nil)), n, nil
}

// ValidateRelPath rejects absolute paths, empty segments, backslashes, NUL bytes, and "..".
func ValidateRelPath(rel string) error {
	if rel == "" || strings.HasPrefix(rel, "/") || strings.ContainsRune(rel, '\\') || strings.ContainsRune(rel, 0) {
		return fmt.Errorf("invalid relative path %q", rel)
	}
	for _, seg := range strings.Split(rel, "/") {
		if seg == "" || seg == "." || seg == ".." {
			return fmt.Errorf("unsafe path segment in %q", rel)
		}
	}
	return nil
}

// ValidateSymlinkTarget ensures symlinks are relative, never contain ".." segments,
// and resolve strictly within the bundle root.
func ValidateSymlinkTarget(linkRelPath, rawTarget string) error {
	if rawTarget == "" || strings.HasPrefix(rawTarget, "/") || strings.ContainsRune(rawTarget, '\\') || strings.ContainsRune(rawTarget, 0) {
		return fmt.Errorf("unsafe symlink %q -> %q", linkRelPath, rawTarget)
	}
	for _, seg := range strings.Split(rawTarget, "/") {
		if seg == ".." || seg == "" {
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
