package delta

import (
	"bytes"
	"crypto/rand"
	"errors"
	"io"
	"os"
	"path/filepath"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/tree"
)

func TestBsdiffAndStreamingBspatch_Roundtrip(t *testing.T) {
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

	populate := func(root string, fw []byte, extraFile bool) {
		_ = os.MkdirAll(filepath.Join(root, "Contents", "Frameworks", "CF.framework", "Versions", "1"), 0o755)
		_ = os.MkdirAll(filepath.Join(root, "Contents", "Resources"), 0o755)
		_ = os.WriteFile(filepath.Join(root, "Contents", "Resources", "icudtl.dat"), unchanged, 0o644)
		_ = os.WriteFile(filepath.Join(root, "Contents", "Frameworks", "CF.framework", "Versions", "1", "CF"), fw, 0o755)
		_ = os.Symlink("1", filepath.Join(root, "Contents", "Frameworks", "CF.framework", "Versions", "Current"))
		_ = os.Symlink("Versions/Current/CF", filepath.Join(root, "Contents", "Frameworks", "CF.framework", "CF"))
		if extraFile {
			_ = os.WriteFile(filepath.Join(root, "Contents", "Resources", "zan-version.json"), []byte(`{"version":"0.3.1"}`), 0o644)
		} else {
			_ = os.WriteFile(filepath.Join(root, "Contents", "Resources", "zan-version.json"), []byte(`{"version":"0.3.0"}`), 0o644)
		}
	}

	populate(oldDir, fwOld, false)
	populate(newDir, fwNew, true)

	deltaPath := filepath.Join(t.TempDir(), "test.zdelta")
	stats, err := BuildDelta(oldDir, newDir, "darwin-arm64", "0.3.0", "0.3.1", deltaPath)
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
	gotTree, err := tree.HashDir(dstDir)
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
