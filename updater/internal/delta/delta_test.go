package delta

import (
	"bytes"
	"crypto/rand"
	"crypto/sha256"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"syscall"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/tree"
)

func TestBsdiffAndStreamingBspatch_Roundtrip(t *testing.T) {
	t.Parallel()
	// Simulate a 2 MB Mach-O binary where header changes slightly, middle shifts by 40 bytes,
	// and a 64 KB code signature blob at the end is completely replaced.
	oldData := make([]byte, 2*1024*1024)
	if _, err := rand.Read(oldData); err != nil {
		t.Fatal(err)
	}
	newData := make([]byte, 0, len(oldData)+40)
	newData = append(newData, oldData[:256]...)
	newData[32] ^= 0x55
	newData = append(newData, bytes.Repeat([]byte{0x90}, 40)...) // 40-byte insertion shifting offsets
	newData = append(newData, oldData[256:len(oldData)-65536]...)
	sigBlob := make([]byte, 65536)
	_, _ = rand.Read(sigBlob)
	newData = append(newData, sigBlob...)

	var patchBuf bytes.Buffer
	if err := Bsdiff(oldData, newData, &patchBuf); err != nil {
		t.Fatalf("Bsdiff failed: %v", err)
	}
	// Patch should be vastly smaller than 2 MB (~70 KB vs 2 MB).
	if patchBuf.Len() > 256*1024 {
		t.Fatalf("expected compact bsdiff patch (<256 KB), got %d bytes", patchBuf.Len())
	}

	var out bytes.Buffer
	n, err := Bspatch(bytes.NewReader(oldData), int64(len(oldData)), bytes.NewReader(patchBuf.Bytes()), int64(patchBuf.Len()), &out)
	if err != nil {
		t.Fatalf("Bspatch failed: %v", err)
	}
	if n != int64(len(newData)) || !bytes.Equal(out.Bytes(), newData) {
		t.Fatalf("reconstructed bytes mismatch: len=%d want=%d", n, len(newData))
	}
}

func TestZDelta_BuildApplyAndTamperRejection(t *testing.T) {
	t.Parallel()
	oldDir := t.TempDir()
	newDir := t.TempDir()

	// Create shared 1 MB unchanged asset (should hit OpCopy = 0 bytes)
	unchanged := make([]byte, 1024*1024)
	_, _ = rand.Read(unchanged)

	// Create 1 MB framework binary with only last 16 KB re-signed (should hit OpPatch)
	fwOld := make([]byte, 1024*1024)
	_, _ = rand.Read(fwOld)
	fwNew := append([]byte(nil), fwOld...)
	fwNew[16] ^= 0xff
	_, _ = rand.Read(fwNew[len(fwNew)-16384:])

	canSymlink := true
	if runtime.GOOS == "windows" {
		probeDir := t.TempDir()
		if err := os.Symlink("target", filepath.Join(probeDir, "probe-link")); err != nil {
			if os.Getenv("CI") == "" && errors.Is(err, syscall.Errno(1314)) {
				canSymlink = false
				t.Logf("running zdelta roundtrip without symlinks on unprivileged local Windows: %v", err)
			} else {
				t.Fatalf("os.Symlink probe failed unexpectedly: %v", err)
			}
		}
	}

	populate := func(root string, fw []byte, extraFile bool) {
		if err := os.MkdirAll(filepath.Join(root, "Contents", "Frameworks", "CF.framework", "Versions", "1"), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.MkdirAll(filepath.Join(root, "Contents", "Resources"), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(root, "Contents", "Resources", "icudtl.dat"), unchanged, 0o644); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(root, "Contents", "Frameworks", "CF.framework", "Versions", "1", "CF"), fw, 0o755); err != nil {
			t.Fatal(err)
		}
		if canSymlink {
			if err := os.Symlink("1", filepath.Join(root, "Contents", "Frameworks", "CF.framework", "Versions", "Current")); err != nil {
				t.Fatal(err)
			}
			if err := os.Symlink(filepath.FromSlash("Versions/Current/CF"), filepath.Join(root, "Contents", "Frameworks", "CF.framework", "CF")); err != nil {
				t.Fatal(err)
			}
		}
		if extraFile {
			if err := os.WriteFile(filepath.Join(root, "Contents", "Resources", "zan-version.json"), []byte(`{"version":"0.3.1"}`), 0o644); err != nil {
				t.Fatal(err)
			}
		} else {
			if err := os.WriteFile(filepath.Join(root, "Contents", "Resources", "zan-version.json"), []byte(`{"version":"0.3.0"}`), 0o644); err != nil {
				t.Fatal(err)
			}
		}
	}

	populate(oldDir, fwOld, false)
	populate(newDir, fwNew, true)

	plat := "darwin-arm64"
	if runtime.GOOS == "windows" {
		plat = "win32-x64"
	}
	deltaPath := filepath.Join(t.TempDir(), "test.zdelta")
	stats, err := BuildDelta(oldDir, newDir, plat, "0.3.0", "0.3.1", deltaPath)
	if err != nil {
		t.Fatalf("BuildDelta failed: %v", err)
	}
	if stats.CopiedFiles != 1 || stats.PatchedFiles != 1 || stats.AddedFiles != 1 {
		t.Fatalf("unexpected delta stats: %+v", stats)
	}
	if stats.DeltaSize > 64*1024 {
		t.Fatalf("expected tiny delta (<64 KB for 2 MB bundle), got %d bytes", stats.DeltaSize)
	}

	dstDir := t.TempDir()
	dm, err := ApplyDelta(oldDir, deltaPath, dstDir, stats.ToTreeSHA)
	if err != nil {
		t.Fatalf("ApplyDelta failed: %v", err)
	}
	if dm.ToTreeSHA256 != stats.ToTreeSHA {
		t.Fatalf("tree hash mismatch: %s vs %s", dm.ToTreeSHA256, stats.ToTreeSHA)
	}
	gotTree, err := tree.HashDirForPlatform(dstDir, plat)
	if err != nil || gotTree != stats.ToTreeSHA {
		t.Fatalf("reconstructed dir hash mismatch: %s vs %s (err=%v)", gotTree, stats.ToTreeSHA, err)
	}

	// Tampering with oldDir base file MUST cause ApplyDelta to reject cleanly.
	_ = os.WriteFile(filepath.Join(oldDir, "Contents", "Resources", "icudtl.dat"), []byte("tampered"), 0o644)
	if _, err := ApplyDelta(oldDir, deltaPath, t.TempDir(), stats.ToTreeSHA); err == nil {
		t.Fatal("expected ApplyDelta to fail when base file was tampered")
	}
}

func TestBspatchExpected_RejectsSizeMismatchAndWin32DeltaParity(t *testing.T) {
	t.Parallel()
	oldData := []byte("hello world 0123456789")
	newData := []byte("hello zan   0123456789")
	var patch bytes.Buffer
	if err := Bsdiff(oldData, newData, &patch); err != nil {
		t.Fatal(err)
	}
	var out bytes.Buffer
	if _, err := BspatchExpected(bytes.NewReader(oldData), int64(len(oldData)), bytes.NewReader(patch.Bytes()), int64(patch.Len()), &out, 999); err == nil {
		t.Fatal("expected BspatchExpected to reject header.newSize != expectedNewSize")
	}

	// P0-2: Windows delta built on Unix (0755 chrome.exe) applies cleanly against 0644 base.
	oldWin := t.TempDir()
	newWin := t.TempDir()
	_ = os.WriteFile(filepath.Join(oldWin, "chrome.exe"), bytes.Repeat([]byte("A"), 40000), 0o755)
	_ = os.WriteFile(filepath.Join(newWin, "chrome.exe"), bytes.Repeat([]byte("B"), 40000), 0o755)
	deltaFile := filepath.Join(t.TempDir(), "win.zdelta")
	stats, err := BuildDelta(oldWin, newWin, "win32-x64", "0.3.0", "0.3.1", deltaFile)
	if err != nil {
		t.Fatal(err)
	}
	// Simulate Windows client where Lstat reports 0644 on base files.
	_ = os.Chmod(filepath.Join(oldWin, "chrome.exe"), 0o644)
	dstWin := t.TempDir()
	if _, err := ApplyDelta(oldWin, deltaFile, dstWin, stats.ToTreeSHA); err != nil {
		t.Fatalf("win32-x64 ApplyDelta failed on 0644 base: %v", err)
	}
}

type errReaderAt struct{ err error }

func (e errReaderAt) ReadAt([]byte, int64) (int, error) { return 0, e.err }

type countingReaderAt struct {
	r     io.ReaderAt
	calls int
}

func (c *countingReaderAt) ReadAt(p []byte, off int64) (int, error) {
	c.calls++
	return c.r.ReadAt(p, off)
}

func TestCachedReaderAt_EdgeCases(t *testing.T) {
	t.Parallel()
	// Spanning multiple 64 KiB blocks + non-aligned tail.
	data := make([]byte, 3*oldCacheBlkSize+1234)
	if _, err := rand.Read(data); err != nil {
		t.Fatal(err)
	}
	counter := &countingReaderAt{r: bytes.NewReader(data)}
	cr := newCachedReaderAt(counter)

	// Negative offset must fail cleanly.
	if _, err := cr.ReadAt(make([]byte, 4), -1); err == nil {
		t.Fatal("expected error on negative offset")
	}

	// Cross-block read + repeated backward/forward seeks inside the same blocks must hit cache.
	buf := make([]byte, 500)
	n, err := cr.ReadAt(buf, oldCacheBlkSize-100)
	if err != nil || n != 500 || !bytes.Equal(buf, data[oldCacheBlkSize-100:oldCacheBlkSize+400]) {
		t.Fatalf("cross-block read mismatch: n=%d err=%v", n, err)
	}
	callsAfterFirst := counter.calls
	for i := 0; i < 100; i++ {
		off := int64(oldCacheBlkSize - 50 + (i%20)*10)
		small := make([]byte, 32)
		if rn, rerr := cr.ReadAt(small, off); rerr != nil || rn != 32 || !bytes.Equal(small, data[off:off+32]) {
			t.Fatalf("cached seek %d mismatch: n=%d err=%v", i, rn, rerr)
		}
	}
	if counter.calls != callsAfterFirst {
		t.Fatalf("expected 0 extra underlying ReadAt calls on cached seeks, got %d", counter.calls-callsAfterFirst)
	}

	// Partial read past EOF returns exact remaining bytes + io.EOF.
	tail := make([]byte, 200)
	n, err = cr.ReadAt(tail, int64(len(data)-50))
	if err != io.EOF || n != 50 || !bytes.Equal(tail[:50], data[len(data)-50:]) {
		t.Fatalf("EOF tail read mismatch: n=%d err=%v", n, err)
	}

	// Underlying non-EOF error propagates without poisoning slot.
	wantErr := errors.New("disk io error")
	ecr := newCachedReaderAt(errReaderAt{err: wantErr})
	if _, err := ecr.ReadAt(make([]byte, 8), 0); !errors.Is(err, wantErr) {
		t.Fatalf("expected %v, got %v", wantErr, err)
	}
}

func fillDeterministic(buf []byte, seed uint64) {
	z := seed
	for i := 0; i < len(buf); i += 8 {
		z += 0x9e3779b97f4a7c15
		x := z
		x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9
		x = (x ^ (x >> 27)) * 0x94d049bb133111eb
		x ^= x >> 31
		for k := 0; k < 8 && i+k < len(buf); k++ {
			buf[i+k] = byte(x >> (8 * k))
		}
	}
}

// Pin the original ZBSDIFF1 output for deterministic multi-window inputs.
func checkPatchHash(t *testing.T, patch []byte, want string) {
	t.Helper()
	if got := fmt.Sprintf("%x", sha256.Sum256(patch)); got != want {
		t.Fatalf("patch SHA-256 = %s, want %s", got, want)
	}
}

func TestBsdiff_LargeBinaryUnalignedShiftAndSymmetricWindow(t *testing.T) {
	t.Parallel()
	t.Run("cdc_unaligned_mid_insert", func(t *testing.T) {
		t.Parallel()
		// 20 MiB (> maxSuffixWindow = 16 MiB) binary with a 2 MiB + 13 B unaligned
		// insertion at 1 MiB. Fixed 16 KiB grid hashing misses all anchors after +13 B
		// and 0-margin 16 MiB windows drop 2 MiB at the chunk boundary (~4.00 MiB patch);
		// Gear CDC re-anchors immediately after the insertion (~2.00 MiB patch).
		const (
			oldSize   = 20 * 1024 * 1024
			insertOff = 1 * 1024 * 1024
			insertLen = 2*1024*1024 + 13
		)
		oldData := make([]byte, oldSize)
		fillDeterministic(oldData, 1)
		insert := make([]byte, insertLen)
		fillDeterministic(insert, 2)

		newData := make([]byte, 0, oldSize+insertLen)
		newData = append(newData, oldData[:insertOff]...)
		newData = append(newData, insert...)
		newData = append(newData, oldData[insertOff:]...)

		var patchBuf bytes.Buffer
		if err := Bsdiff(oldData, newData, &patchBuf); err != nil {
			t.Fatalf("Bsdiff failed: %v", err)
		}
		checkPatchHash(t, patchBuf.Bytes(), "7cc99ad62c0c31aea2cc65963ac24135055f51b32fd08c78d6c8e717afa0684c")
		// Must stay tightly bounded near insertLen (<= 2.50 MiB; main explodes to ~4.00 MiB).
		maxPatch := insertLen + 512*1024
		if patchBuf.Len() > maxPatch {
			t.Fatalf("expected compact CDC patch (<= %d bytes), got %d bytes", maxPatch, patchBuf.Len())
		}

		var out bytes.Buffer
		n, err := Bspatch(bytes.NewReader(oldData), int64(len(oldData)), bytes.NewReader(patchBuf.Bytes()), int64(patchBuf.Len()), &out)
		if err != nil {
			t.Fatalf("Bspatch failed: %v", err)
		}
		if n != int64(len(newData)) || !bytes.Equal(out.Bytes(), newData) {
			t.Fatalf("roundtrip mismatch: len=%d want=%d", n, len(newData))
		}
	})

	t.Run("symmetric_window_relocated_gap", func(t *testing.T) {
		t.Parallel()
		// 20 MiB binary with a 2 MiB + 37 B insertion followed by a 17 MiB (> maxSuffixWindow)
		// region where 1 byte every 2 KiB is mutated (so ZERO CDC anchors exist inside it,
		// forcing flushGap across multiple chunks with a 2 MiB shift). Without the symmetric
		// +-4 MiB old window, chunk 2 misses 2 MiB of shifted old bytes (~4.01 MiB patch vs ~2.01 MiB).
		const (
			oldSize   = 20 * 1024 * 1024
			insertLen = 2*1024*1024 + 37
		)
		oldData := make([]byte, oldSize)
		fillDeterministic(oldData, 3)
		insert := make([]byte, insertLen)
		fillDeterministic(insert, 4)

		newData := make([]byte, 0, oldSize+insertLen)
		newData = append(newData, oldData[:1*1024*1024]...)
		newData = append(newData, insert...)
		relocRegion := append([]byte(nil), oldData[1*1024*1024:18*1024*1024]...)
		for i := 0; i < len(relocRegion); i += 2048 {
			relocRegion[i] ^= 0x01
		}
		newData = append(newData, relocRegion...)
		// Swap two 1 MiB blocks inside the remaining tail to exercise negative seeks.
		newData = append(newData, oldData[19*1024*1024:20*1024*1024]...)
		newData = append(newData, oldData[18*1024*1024:19*1024*1024]...)

		var patchBuf bytes.Buffer
		if err := Bsdiff(oldData, newData, &patchBuf); err != nil {
			t.Fatalf("Bsdiff failed: %v", err)
		}
		checkPatchHash(t, patchBuf.Bytes(), "623df0baa80b0d223144023e0ee8c9c5e50ed35eef7be870f9f2e21a2bab1a75")
		// Must stay tightly bounded near insertLen (<= 2.50 MiB; main explodes to ~4.01 MiB).
		maxPatch := insertLen + 512*1024
		if patchBuf.Len() > maxPatch {
			t.Fatalf("expected compact symmetric-window patch (<= %d bytes), got %d bytes", maxPatch, patchBuf.Len())
		}

		var out bytes.Buffer
		n, err := Bspatch(bytes.NewReader(oldData), int64(len(oldData)), bytes.NewReader(patchBuf.Bytes()), int64(patchBuf.Len()), &out)
		if err != nil {
			t.Fatalf("Bspatch failed: %v", err)
		}
		if n != int64(len(newData)) || !bytes.Equal(out.Bytes(), newData) {
			t.Fatalf("roundtrip mismatch: len=%d want=%d", n, len(newData))
		}
	})
}

func TestBsdiff_ExhaustedOldTailAndPrepend(t *testing.T) {
	t.Parallel()
	const oldSize = 18 * 1024 * 1024
	oldData := make([]byte, oldSize)
	fillDeterministic(oldData, 10)

	t.Run("trailing_append_past_old_eof", func(t *testing.T) {
		t.Parallel()
		tail := make([]byte, 8*1024*1024)
		fillDeterministic(tail, 11)
		newData := make([]byte, 0, oldSize+len(tail))
		newData = append(newData, oldData...)
		newData = append(newData, tail...)

		var patchBuf bytes.Buffer
		if err := Bsdiff(oldData, newData, &patchBuf); err != nil {
			t.Fatalf("Bsdiff trailing append failed: %v", err)
		}
		checkPatchHash(t, patchBuf.Bytes(), "ef732a3b67540e1c1ef98f01b954872f7dd89607b38a2cf8f0838c418d986a6c")
		var out bytes.Buffer
		n, err := Bspatch(bytes.NewReader(oldData), int64(len(oldData)), bytes.NewReader(patchBuf.Bytes()), int64(patchBuf.Len()), &out)
		if err != nil {
			t.Fatalf("Bspatch trailing append failed: %v", err)
		}
		if n != int64(len(newData)) || !bytes.Equal(out.Bytes(), newData) {
			t.Fatalf("trailing append roundtrip mismatch: len=%d want=%d", n, len(newData))
		}
	})

	t.Run("prepend_before_old_start", func(t *testing.T) {
		t.Parallel()
		head := make([]byte, 4*1024*1024+19)
		fillDeterministic(head, 12)
		newData := make([]byte, 0, oldSize+len(head))
		newData = append(newData, head...)
		newData = append(newData, oldData...)

		var patchBuf bytes.Buffer
		if err := Bsdiff(oldData, newData, &patchBuf); err != nil {
			t.Fatalf("Bsdiff prepend failed: %v", err)
		}
		checkPatchHash(t, patchBuf.Bytes(), "71daa9898fe2f8f49bf959e393b6c63a10678575b999bf61757fed84d394bafe")
		if patchBuf.Len() > len(head)+512*1024 {
			t.Fatalf("expected compact prepend patch, got %d bytes", patchBuf.Len())
		}
		var out bytes.Buffer
		n, err := Bspatch(bytes.NewReader(oldData), int64(len(oldData)), bytes.NewReader(patchBuf.Bytes()), int64(patchBuf.Len()), &out)
		if err != nil {
			t.Fatalf("Bspatch prepend failed: %v", err)
		}
		if n != int64(len(newData)) || !bytes.Equal(out.Bytes(), newData) {
			t.Fatalf("prepend roundtrip mismatch: len=%d want=%d", n, len(newData))
		}
	})
}
