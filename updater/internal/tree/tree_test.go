package tree

import (
	"archive/tar"
	"compress/gzip"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"syscall"
	"testing"
	"time"
)

// isWindowsSymlinkPrivilegeErr returns true only when running locally (non-CI)
// on Windows and os.Symlink failed specifically with ERROR_PRIVILEGE_NOT_HELD (1314).
func isWindowsSymlinkPrivilegeErr(err error) bool {
	return runtime.GOOS == "windows" && os.Getenv("CI") == "" && errors.Is(err, syscall.Errno(1314))
}

func TestScanDir_DeterminismSymlinksAndHardlinks(t *testing.T) {
	dir := t.TempDir()
	fwDir := filepath.Join(dir, "Contents", "Frameworks", "Chromium.framework")
	verDir := filepath.Join(fwDir, "Versions", "159.0")
	if err := os.MkdirAll(verDir, 0o755); err != nil {
		t.Fatal(err)
	}
	binPath := filepath.Join(verDir, "Chromium")
	if err := os.WriteFile(binPath, []byte("mach-o-payload"), 0o755); err != nil {
		t.Fatal(err)
	}
	hasSymlinks := true
	if err := os.Symlink("159.0", filepath.Join(fwDir, "Versions", "Current")); err != nil {
		if isWindowsSymlinkPrivilegeErr(err) {
			hasSymlinks = false
			t.Logf("skipping live os.Symlink assertions on unprivileged local Windows: %v", err)
		} else {
			t.Fatal(err)
		}
	}
	if hasSymlinks {
		if err := os.Symlink(filepath.FromSlash("Versions/Current/Chromium"), filepath.Join(fwDir, "Chromium")); err != nil {
			t.Fatal(err)
		}
	}

	h1, err := HashDir(dir)
	if err != nil {
		t.Fatalf("HashDir failed: %v", err)
	}
	// Changing mtime must not change canonical treeSha256 (P1-7).
	past := time.Date(2020, 1, 1, 0, 0, 0, 0, time.UTC)
	_ = os.Chtimes(binPath, past, past)
	h2, err := HashDir(dir)
	if err != nil || h1 != h2 {
		t.Fatalf("treeSha256 changed after mtime update: %s vs %s (err=%v)", h1, h2, err)
	}

	// Escaping symlink MUST be rejected.
	if hasSymlinks {
		badSymDir := t.TempDir()
		if err := os.Symlink(filepath.FromSlash("../outside"), filepath.Join(badSymDir, "escape")); err != nil {
			t.Fatal(err)
		}
		if _, err := HashDir(badSymDir); err == nil {
			t.Fatal("expected escaping symlink to fail HashDir")
		}
	}

	// Hardlink MUST be rejected on Unix.
	if runtime.GOOS != "windows" {
		hlDir := t.TempDir()
		p1 := filepath.Join(hlDir, "a.bin")
		p2 := filepath.Join(hlDir, "b.bin")
		if err := os.WriteFile(p1, []byte("same"), 0o644); err != nil {
			t.Fatal(err)
		}
		if err := os.Link(p1, p2); err != nil {
			t.Fatal(err)
		}
		if _, err := HashDir(hlDir); err == nil {
			t.Fatal("expected hardlink to fail HashDir")
		}
		if _, err := HashInstalledDeltaBase(hlDir, "darwin-arm64"); err == nil {
			t.Fatal("installed base must reject hard links on files other than the main executable")
		}
	}
}

func TestPackAndExtractShellTarGz_Safety(t *testing.T) {
	src := t.TempDir()
	if err := os.WriteFile(filepath.Join(src, "index.html"), []byte("<html>zan</html>"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(src, "shell.js"), []byte("console.log('ok')"), 0o644); err != nil {
		t.Fatal(err)
	}
	tarPath := filepath.Join(t.TempDir(), "zan-shell.tar.gz")
	sha, sz, err := PackShellTarGz(src, tarPath)
	if err != nil || sha == "" || sz <= 0 {
		t.Fatalf("PackShellTarGz failed: sha=%s sz=%d err=%v", sha, sz, err)
	}
	dst := t.TempDir()
	if err := ExtractShellTarGz(tarPath, dst); err != nil {
		t.Fatalf("ExtractShellTarGz failed: %v", err)
	}
	hSrc, _ := HashDir(src)
	hDst, _ := HashDir(dst)
	if hSrc != hDst {
		t.Fatalf("extracted shell tree mismatch: %s != %s", hSrc, hDst)
	}

	// Case-insensitive collision in tar archive MUST be rejected.
	badTar := filepath.Join(t.TempDir(), "collision.tar.gz")
	f, _ := os.Create(badTar)
	gz := gzip.NewWriter(f)
	tw := tar.NewWriter(gz)
	for _, name := range []string{"index.html", "Index.html"} {
		_ = tw.WriteHeader(&tar.Header{Name: name, Mode: 0o644, Size: 2, Typeflag: tar.TypeReg})
		_, _ = tw.Write([]byte("hi"))
	}
	_ = tw.Close()
	_ = gz.Close()
	_ = f.Close()
	if err := ExtractShellTarGz(badTar, t.TempDir()); err == nil {
		t.Fatal("expected case collision in shell tar to be rejected")
	}
}

func TestTree_WindowsExecBitParityAndPathSafety(t *testing.T) {
	// P0-2: win32-x64 hash must be identical whether chrome.exe has 0755 (Linux CI) or 0644 (Windows Lstat).
	dirA := t.TempDir()
	dirB := t.TempDir()
	_ = os.WriteFile(filepath.Join(dirA, "chrome.exe"), []byte("pe-binary"), 0o755)
	_ = os.WriteFile(filepath.Join(dirB, "chrome.exe"), []byte("pe-binary"), 0o644)

	hA, err := HashDirForPlatform(dirA, "win32-x64")
	if err != nil {
		t.Fatal(err)
	}
	hB, err := HashDirForPlatform(dirB, "win32-x64")
	if err != nil {
		t.Fatal(err)
	}
	if hA != hB {
		t.Fatalf("win32-x64 treeSha256 diverged on exec bit: %s != %s", hA, hB)
	}

	// darwin-arm64 MUST still distinguish exec bits on POSIX filesystems.
	// Windows NTFS does not persist POSIX 0111 executable bits.
	if runtime.GOOS != "windows" {
		hMacA, _ := HashDirForPlatform(dirA, "darwin-arm64")
		hMacB, _ := HashDirForPlatform(dirB, "darwin-arm64")
		if hMacA == hMacB {
			t.Fatalf("darwin-arm64 treeSha256 should distinguish exec bit")
		}
	}

	// P2: Control chars, colons/ADS, and Windows reserved device names (incl. superscript aliases) MUST be rejected.
	for _, bad := range []string{
		"foo\nbar", "foo\tbar", "file:stream", "C:/win",
		"sub/CON.txt", "nul", "COM1", "COM¹", "com².txt", "COM³", "LPT¹", "lpt².log", "LPT³",
	} {
		if err := ValidateRelPath(bad); err == nil {
			t.Errorf("expected ValidateRelPath(%q) to fail", bad)
		}
	}
}

func TestNormalizeReadlinkTarget_WindowsAndUnixSafety(t *testing.T) {
	// Windows os.Readlink returns native backslashes for safe relative symlinks.
	got := NormalizeReadlinkTarget(`Versions\Current\Chromium`, "windows")
	if got != "Versions/Current/Chromium" {
		t.Fatalf("expected forward slashes, got %q", got)
	}
	if err := ValidateSymlinkTarget("Contents/Frameworks/Chromium.framework/Chromium", got); err != nil {
		t.Fatalf("safe normalized Windows relative symlink rejected: %v", err)
	}

	// Unsafe Windows symlink targets MUST still be rejected after normalization.
	for _, bad := range []string{
		`..\outside`,
		`sub\..\outside`,
		`C:\Windows\System32\cmd.exe`,
		`\Windows\System32`,
		`\\server\share\file`,
		`\\?\C:\Windows\foo`,
		`sub\CON.txt`,
		`sub\COM¹`,
		`sub\COM².bin`,
		`sub\COM³`,
		`sub\LPT¹`,
		`sub\LPT²`,
		`sub\LPT³.dat`,
	} {
		norm := NormalizeReadlinkTarget(bad, "windows")
		if err := ValidateSymlinkTarget("a/link", norm); err == nil {
			t.Errorf("expected unsafe Windows symlink target %q (norm=%q) to fail", bad, norm)
		}
	}

	// On Unix, literal backslashes in symlink targets remain disallowed.
	unixRaw := NormalizeReadlinkTarget(`Versions\Current\Chromium`, "darwin")
	if err := ValidateSymlinkTarget("Contents/Frameworks/Chromium.framework/Chromium", unixRaw); err == nil {
		t.Fatalf("expected literal backslash symlink target on Unix to fail")
	}
}
