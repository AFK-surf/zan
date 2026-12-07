package client

import (
	"archive/tar"
	"archive/zip"
	"compress/gzip"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"

	"github.com/AFK-surf/zan/updater/internal/tree"
)

const maxFullAppBytes = 2 * 1024 * 1024 * 1024 // 2 GiB safety cap

// ExtractTarGzBundle extracts a macOS Zan-<ver>-darwin-arm64.tar.gz archive into dstDir,
// stripping a single top-level wrapper directory (e.g. "Zan.app/") so dstDir IS the bundle root.
// Enforces path traversal, symlink safety, case-collision, and uncompressed byte limits.
func ExtractTarGzBundle(tarGzPath, dstDir string) error {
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
	if err := os.MkdirAll(dstDir, 0o755); err != nil {
		return err
	}

	seenLower := make(map[string]string)
	var totalBytes int64
	topPrefix := ""

	for {
		hdr, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return err
		}
		rawName := strings.TrimPrefix(filepath.ToSlash(hdr.Name), "./")
		rawName = strings.TrimSuffix(rawName, "/")
		if rawName == "" || rawName == "." {
			continue
		}
		if topPrefix == "" {
			if idx := strings.IndexByte(rawName, '/'); idx >= 0 {
				topPrefix = rawName[:idx+1]
			} else if hdr.Typeflag == tar.TypeDir {
				topPrefix = rawName + "/"
				continue
			}
		}
		rel := rawName
		if topPrefix != "" && strings.HasPrefix(rel, topPrefix) {
			rel = strings.TrimPrefix(rel, topPrefix)
		} else if topPrefix != "" && rel+"/" == topPrefix {
			continue
		}
		if rel == "" {
			continue
		}
		if err := tree.ValidateRelPath(rel); err != nil {
			return err
		}
		lower := strings.ToLower(rel)
		if prev, exists := seenLower[lower]; exists && prev != rel {
			return fmt.Errorf("case collision in tar archive: %q vs %q", prev, rel)
		}
		seenLower[lower] = rel

		target := filepath.Join(dstDir, filepath.FromSlash(rel))
		switch hdr.Typeflag {
		case tar.TypeDir:
			if err := os.MkdirAll(target, 0o755); err != nil {
				return err
			}
		case tar.TypeSymlink:
			if err := tree.ValidateSymlinkTarget(rel, hdr.Linkname); err != nil {
				return err
			}
			if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
				return err
			}
			if err := os.Symlink(filepath.FromSlash(hdr.Linkname), target); err != nil {
				return err
			}
		case tar.TypeReg, tar.TypeRegA:
			if hdr.Size < 0 || totalBytes+hdr.Size > maxFullAppBytes {
				return fmt.Errorf("tar archive exceeds max uncompressed size")
			}
			if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
				return err
			}
			mode := os.FileMode(0o644)
			if hdr.Mode&0o111 != 0 {
				mode = 0o755
			}
			out, err := os.OpenFile(target, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, mode)
			if err != nil {
				return err
			}
			n, copyErr := io.Copy(out, io.LimitReader(tr, maxFullAppBytes-totalBytes+1))
			closeErr := out.Close()
			if copyErr != nil {
				return copyErr
			}
			if closeErr != nil {
				return closeErr
			}
			totalBytes += n
			if totalBytes > maxFullAppBytes {
				return fmt.Errorf("tar archive uncompressed bytes exceeded limit")
			}
		default:
			return fmt.Errorf("disallowed tar entry type %q for %q", string(hdr.Typeflag), rel)
		}
	}
	return nil
}

// ExtractZipBundle extracts a Windows Zan-<ver>-win32-x64.zip archive into dstDir,
// stripping an optional single top-level wrapper directory (e.g. "Zan/") if all entries share it.
func ExtractZipBundle(zipPath, dstDir string) error {
	zr, err := zip.OpenReader(zipPath)
	if err != nil {
		return err
	}
	defer zr.Close()

	// Detect if every entry sits under a single common top-level directory (e.g. "Zan/").
	commonPrefix := ""
	allSharePrefix := len(zr.File) > 0
	for _, zf := range zr.File {
		name := strings.TrimPrefix(strings.ReplaceAll(zf.Name, "\\", "/"), "./")
		if name == "" {
			continue
		}
		idx := strings.IndexByte(name, '/')
		if idx <= 0 {
			allSharePrefix = false
			break
		}
		prefix := name[:idx+1]
		if commonPrefix == "" {
			commonPrefix = prefix
		} else if commonPrefix != prefix {
			allSharePrefix = false
			break
		}
	}
	if !allSharePrefix {
		commonPrefix = ""
	}

	if err := os.MkdirAll(dstDir, 0o755); err != nil {
		return err
	}
	seenLower := make(map[string]string)
	var totalBytes int64

	for _, zf := range zr.File {
		name := strings.TrimPrefix(strings.ReplaceAll(zf.Name, "\\", "/"), "./")
		if commonPrefix != "" {
			name = strings.TrimPrefix(name, commonPrefix)
		}
		name = strings.TrimSuffix(name, "/")
		if name == "" || name == "." {
			continue
		}
		if err := tree.ValidateRelPath(name); err != nil {
			return err
		}
		lower := strings.ToLower(name)
		if prev, exists := seenLower[lower]; exists && prev != name {
			return fmt.Errorf("case collision in zip archive: %q vs %q", prev, name)
		}
		seenLower[lower] = name

		target := filepath.Join(dstDir, filepath.FromSlash(name))
		mode := zf.Mode()
		if mode&os.ModeSymlink != 0 {
			return fmt.Errorf("symlinks disallowed in Windows zip bundle: %q", name)
		}
		if zf.FileInfo().IsDir() {
			if err := os.MkdirAll(target, 0o755); err != nil {
				return err
			}
			continue
		}
		if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
			return err
		}
		rc, err := zf.Open()
		if err != nil {
			return err
		}
		perm := os.FileMode(0o644)
		if mode&0o111 != 0 || strings.HasSuffix(strings.ToLower(name), ".exe") {
			perm = 0o755
		}
		out, err := os.OpenFile(target, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, perm)
		if err != nil {
			rc.Close()
			return err
		}
		n, copyErr := io.Copy(out, io.LimitReader(rc, maxFullAppBytes-totalBytes+1))
		closeErr := out.Close()
		rc.Close()
		if copyErr != nil {
			return copyErr
		}
		if closeErr != nil {
			return closeErr
		}
		totalBytes += n
		if totalBytes > maxFullAppBytes {
			return fmt.Errorf("zip archive uncompressed bytes exceeded limit")
		}
	}
	return nil
}
