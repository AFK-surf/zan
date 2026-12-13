package delta

import (
	"archive/tar"
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"sync/atomic"

	"github.com/AFK-surf/zan/updater/internal/tree"
	"github.com/klauspost/compress/zstd"
)

const (
	DeltaFormatV1      = "zdelta-v1"
	minPatchFileBytes  = 32 * 1024
	manifestEntryName  = "delta-manifest.json"
	maxManifestBytes   = 16 * 1024 * 1024
	maxPayloadFileSize = 2 * 1024 * 1024 * 1024
)

// OpType defines how each target entry in a .zdelta bundle is reconstructed.
type OpType string

const (
	OpDir     OpType = "dir"
	OpSymlink OpType = "symlink"
	OpCopy    OpType = "copy"
	OpPatch   OpType = "patch"
	OpAdd     OpType = "add"
)

// DeltaEntry describes one node in the target bundle tree.
type DeltaEntry struct {
	Path       string `json:"path"`
	Op         OpType `json:"op"`
	Executable bool   `json:"executable,omitempty"`
	LinkTarget string `json:"linkTarget,omitempty"`
	FromPath   string `json:"fromPath,omitempty"`
	FromSHA256 string `json:"fromSha256,omitempty"`
	ToSHA256   string `json:"toSha256,omitempty"`
	ToSize     int64  `json:"toSize,omitempty"`
	PayloadKey string `json:"payloadKey,omitempty"` // tar member path for OpPatch / OpAdd
}

// DeltaManifest is embedded as the first entry of a .zdelta (tar.zst) archive.
type DeltaManifest struct {
	Format         string       `json:"format"`
	Platform       string       `json:"platform"`
	FromVersion    string       `json:"fromVersion"`
	ToVersion      string       `json:"toVersion"`
	FromTreeSHA256 string       `json:"fromTreeSha256"`
	ToTreeSHA256   string       `json:"toTreeSha256"`
	Entries        []DeltaEntry `json:"entries"`
}

// BuildStats summarizes delta generation efficiency.
type BuildStats struct {
	DeltaSHA256   string
	DeltaSize     int64
	FromTreeSHA   string
	ToTreeSHA     string
	CopiedFiles   int
	PatchedFiles  int
	AddedFiles    int
	CopiedBytes   int64
	PatchedBytes  int64
	AddedBytes    int64
}

// BuildDelta constructs a .zdelta (tar.zst) incremental package from oldDir -> newDir.
// Unchanged files are emitted as zero-byte OpCopy references; changed files >= 32 KiB
// use ZBSDIFF1 binary patches (falling back to OpAdd if the patch is not smaller).
func BuildDelta(oldDir, newDir, platform, fromVer, toVer, outPath string) (*BuildStats, error) {
	oldSnap, err := tree.ScanDirForPlatform(oldDir, platform)
	if err != nil {
		return nil, fmt.Errorf("scan old tree: %w", err)
	}
	newSnap, err := tree.ScanDirForPlatform(newDir, platform)
	if err != nil {
		return nil, fmt.Errorf("scan new tree: %w", err)
	}

	// Index old regular files by SHA-256 so moved/renamed identical files still hit OpCopy (0 bytes).
	oldByHash := make(map[string]string, len(oldSnap.Entries))
	for _, e := range oldSnap.Entries {
		if e.Type == tree.TypeFile {
			if _, ok := oldByHash[e.SHA256]; !ok {
				oldByHash[e.SHA256] = e.Path
			}
		}
	}

	stageDir, err := os.MkdirTemp("", "zan-zdelta-build-*")
	if err != nil {
		return nil, err
	}
	defer os.RemoveAll(stageDir)

	stats := &BuildStats{
		FromTreeSHA: oldSnap.TreeSHA256,
		ToTreeSHA:   newSnap.TreeSHA256,
	}

	type payloadItem struct {
		tarName  string
		diskPath string
		size     int64
	}
	var payloads []payloadItem
	entries := make([]DeltaEntry, 0, len(newSnap.Entries))
	payloadSeq := 0

	for _, ne := range newSnap.Entries {
		switch ne.Type {
		case tree.TypeDir:
			entries = append(entries, DeltaEntry{Path: ne.Path, Op: OpDir})
		case tree.TypeSymlink:
			entries = append(entries, DeltaEntry{Path: ne.Path, Op: OpSymlink, LinkTarget: ne.LinkTarget})
		case tree.TypeFile:
			// 1. Exact same content at same path or anywhere in old bundle -> zero-byte OpCopy.
			if oe, ok := oldSnap.ByPath[ne.Path]; ok && oe.Type == tree.TypeFile && oe.SHA256 == ne.SHA256 {
				entries = append(entries, DeltaEntry{
					Path:       ne.Path,
					Op:         OpCopy,
					Executable: ne.Executable,
					FromPath:   oe.Path,
					FromSHA256: oe.SHA256,
					ToSHA256:   ne.SHA256,
					ToSize:     ne.Size,
				})
				stats.CopiedFiles++
				stats.CopiedBytes += ne.Size
				continue
			}
			if samePath, ok := oldByHash[ne.SHA256]; ok {
				entries = append(entries, DeltaEntry{
					Path:       ne.Path,
					Op:         OpCopy,
					Executable: ne.Executable,
					FromPath:   samePath,
					FromSHA256: ne.SHA256,
					ToSHA256:   ne.SHA256,
					ToSize:     ne.Size,
				})
				stats.CopiedFiles++
				stats.CopiedBytes += ne.Size
				continue
			}

			newFilePath := filepath.Join(newDir, filepath.FromSlash(ne.Path))
			// 2. Modified file at same path >= 32 KiB -> attempt ZBSDIFF1 patch.
			if oe, ok := oldSnap.ByPath[ne.Path]; ok && oe.Type == tree.TypeFile && ne.Size >= minPatchFileBytes && oe.Size >= minPatchFileBytes {
				oldFilePath := filepath.Join(oldDir, filepath.FromSlash(oe.Path))
				oldRaw, err1 := os.ReadFile(oldFilePath)
				newRaw, err2 := os.ReadFile(newFilePath)
				if err1 == nil && err2 == nil {
					patchFile := filepath.Join(stageDir, fmt.Sprintf("patch-%d.zbsdiff", payloadSeq))
					pf, err := os.Create(patchFile)
					if err != nil {
						return nil, err
					}
					diffErr := Bsdiff(oldRaw, newRaw, pf)
					closeErr := pf.Close()
					if diffErr == nil && closeErr == nil {
						pst, statErr := os.Stat(patchFile)
						// Compare patch size against raw compressed new size (keep patch if meaningfully smaller).
						if statErr == nil && pst.Size() < (ne.Size*3)/4 {
							payloadSeq++
							key := fmt.Sprintf("patches/%06d.zbsdiff", payloadSeq)
							payloads = append(payloads, payloadItem{
								tarName:  key,
								diskPath: patchFile,
								size:     pst.Size(),
							})
							entries = append(entries, DeltaEntry{
								Path:       ne.Path,
								Op:         OpPatch,
								Executable: ne.Executable,
								FromPath:   oe.Path,
								FromSHA256: oe.SHA256,
								ToSHA256:   ne.SHA256,
								ToSize:     ne.Size,
								PayloadKey: key,
							})
							stats.PatchedFiles++
							stats.PatchedBytes += pst.Size()
							continue
						}
					}
					_ = os.Remove(patchFile)
				}
			}

			// 3. Fallback: OpAdd (compressed by outer tar.zst stream).
			payloadSeq++
			key := fmt.Sprintf("adds/%06d.bin", payloadSeq)
			payloads = append(payloads, payloadItem{
				tarName:  key,
				diskPath: newFilePath,
				size:     ne.Size,
			})
			entries = append(entries, DeltaEntry{
				Path:       ne.Path,
				Op:         OpAdd,
				Executable: ne.Executable,
				ToSHA256:   ne.SHA256,
				ToSize:     ne.Size,
				PayloadKey: key,
			})
			stats.AddedFiles++
			stats.AddedBytes += ne.Size
		}
	}

	dm := DeltaManifest{
		Format:         DeltaFormatV1,
		Platform:       platform,
		FromVersion:    fromVer,
		ToVersion:      toVer,
		FromTreeSHA256: oldSnap.TreeSHA256,
		ToTreeSHA256:   newSnap.TreeSHA256,
		Entries:        entries,
	}
	dmBytes, err := json.MarshalIndent(dm, "", "  ")
	if err != nil {
		return nil, err
	}

	if err := os.MkdirAll(filepath.Dir(outPath), 0o755); err != nil {
		return nil, err
	}
	tmpOut := outPath + ".tmp"
	outF, err := os.OpenFile(tmpOut, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o644)
	if err != nil {
		return nil, err
	}
	cleanup := true
	defer func() {
		outF.Close()
		if cleanup {
			_ = os.Remove(tmpOut)
		}
	}()

	h := sha256.New()
	mw := io.MultiWriter(outF, h)
	zw, err := zstd.NewWriter(mw, zstd.WithEncoderLevel(zstd.SpeedDefault))
	if err != nil {
		return nil, err
	}
	tw := tar.NewWriter(zw)

	if err := tw.WriteHeader(&tar.Header{
		Name:     manifestEntryName,
		Mode:     0o644,
		Size:     int64(len(dmBytes)),
		Typeflag: tar.TypeReg,
	}); err != nil {
		return nil, err
	}
	if _, err := tw.Write(dmBytes); err != nil {
		return nil, err
	}

	for _, p := range payloads {
		if err := tw.WriteHeader(&tar.Header{
			Name:     p.tarName,
			Mode:     0o644,
			Size:     p.size,
			Typeflag: tar.TypeReg,
		}); err != nil {
			return nil, err
		}
		sf, err := os.Open(p.diskPath)
		if err != nil {
			return nil, err
		}
		_, copyErr := io.Copy(tw, sf)
		sf.Close()
		if copyErr != nil {
			return nil, copyErr
		}
	}

	if err := tw.Close(); err != nil {
		return nil, err
	}
	if err := zw.Close(); err != nil {
		return nil, err
	}
	st, err := outF.Stat()
	if err != nil {
		return nil, err
	}
	if err := outF.Sync(); err != nil {
		return nil, err
	}
	if err := outF.Close(); err != nil {
		return nil, err
	}
	if err := os.Rename(tmpOut, outPath); err != nil {
		return nil, err
	}
	cleanup = false

	stats.DeltaSHA256 = hex.EncodeToString(h.Sum(nil))
	stats.DeltaSize = st.Size()
	return stats, nil
}

// ApplyDelta reconstructs a bit-for-bit identical target tree in dstDir from oldDir + deltaPath.
// All files are created fresh (zero xattrs copied), patched in O(1) streaming memory, verified
// per-file by SHA-256, and verified end-to-end against expectedToTreeSHA256.
func ApplyDelta(oldDir, deltaPath, dstDir, expectedToTreeSHA256 string) (*DeltaManifest, error) {
	return ApplyDeltaWithTempDir(oldDir, deltaPath, dstDir, expectedToTreeSHA256, "")
}

// ApplyDeltaWithTempDir is ApplyDelta with an explicit base directory for scratch
// patch files (e.g., an admin-only private dir during elevated Windows machine-apply).
func ApplyDeltaWithTempDir(oldDir, deltaPath, dstDir, expectedToTreeSHA256, tempBaseDir string) (*DeltaManifest, error) {
	f, err := os.Open(deltaPath)
	if err != nil {
		return nil, err
	}
	defer f.Close()

	zr, err := zstd.NewReader(f, zstd.WithDecoderConcurrency(1))
	if err != nil {
		return nil, err
	}
	defer zr.Close()

	tr := tar.NewReader(zr)

	// First tar entry MUST be delta-manifest.json.
	hdr, err := tr.Next()
	if err != nil {
		return nil, fmt.Errorf("read delta manifest header: %w", err)
	}
	if hdr.Name != manifestEntryName || hdr.Size <= 0 || hdr.Size > maxManifestBytes {
		return nil, fmt.Errorf("invalid first delta entry %q (size=%d)", hdr.Name, hdr.Size)
	}
	var mbuf bytes.Buffer
	if _, err := io.CopyN(&mbuf, tr, hdr.Size); err != nil {
		return nil, err
	}
	var dm DeltaManifest
	if err := json.Unmarshal(mbuf.Bytes(), &dm); err != nil {
		return nil, fmt.Errorf("parse delta-manifest.json: %w", err)
	}
	if dm.Format != DeltaFormatV1 {
		return nil, fmt.Errorf("unsupported delta format %q", dm.Format)
	}
	if expectedToTreeSHA256 != "" && dm.ToTreeSHA256 != expectedToTreeSHA256 {
		return nil, fmt.Errorf("delta toTreeSha256 mismatch: manifest=%s expected=%s", dm.ToTreeSHA256, expectedToTreeSHA256)
	}

	// Validate all target paths & build lookup by payloadKey.
	seenLower := make(map[string]string, len(dm.Entries))
	byPayload := make(map[string]DeltaEntry)
	for _, e := range dm.Entries {
		switch e.Op {
		case OpDir, OpSymlink, OpCopy, OpPatch, OpAdd:
		default:
			return nil, fmt.Errorf("unknown delta op %q for %s", e.Op, e.Path)
		}
		if err := tree.ValidateRelPath(e.Path); err != nil {
			return nil, fmt.Errorf("delta entry path: %w", err)
		}
		lower := strings.ToLower(e.Path)
		if prev, exists := seenLower[lower]; exists {
			return nil, fmt.Errorf("delta case-insensitive collision: %q vs %q", prev, e.Path)
		}
		seenLower[lower] = e.Path
		if e.Op == OpSymlink {
			if err := tree.ValidateSymlinkTarget(e.Path, e.LinkTarget); err != nil {
				return nil, err
			}
		}
		if e.Op == OpCopy || e.Op == OpPatch {
			if err := tree.ValidateRelPath(e.FromPath); err != nil {
				return nil, fmt.Errorf("delta fromPath: %w", err)
			}
		}
		if e.Op == OpPatch || e.Op == OpAdd {
			if e.PayloadKey == "" {
				return nil, fmt.Errorf("missing payloadKey for %s", e.Path)
			}
			if _, dup := byPayload[e.PayloadKey]; dup {
				return nil, fmt.Errorf("duplicate payloadKey %q", e.PayloadKey)
			}
			byPayload[e.PayloadKey] = e
		}
	}

	if err := os.MkdirAll(dstDir, 0o755); err != nil {
		return nil, err
	}

	// Pass 1: Create directories and symlinks sequentially, then copy unchanged files in parallel.
	var copyEntries []DeltaEntry
	for _, e := range dm.Entries {
		dstPath := filepath.Join(dstDir, filepath.FromSlash(e.Path))
		switch e.Op {
		case OpDir:
			if err := os.MkdirAll(dstPath, 0o755); err != nil {
				return nil, err
			}
		case OpSymlink:
			if err := os.MkdirAll(filepath.Dir(dstPath), 0o755); err != nil {
				return nil, err
			}
			if err := os.Symlink(filepath.FromSlash(e.LinkTarget), dstPath); err != nil {
				return nil, err
			}
		case OpCopy:
			if err := os.MkdirAll(filepath.Dir(dstPath), 0o755); err != nil {
				return nil, err
			}
			copyEntries = append(copyEntries, e)
		}
	}
	if len(copyEntries) > 0 {
		workers := runtime.GOMAXPROCS(0)
		if workers > 8 {
			workers = 8
		}
		if workers < 1 {
			workers = 1
		}
		if workers > len(copyEntries) {
			workers = len(copyEntries)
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
					if i >= len(copyEntries) {
						return
					}
					e := copyEntries[i]
					srcPath := filepath.Join(oldDir, filepath.FromSlash(e.FromPath))
					dstPath := filepath.Join(dstDir, filepath.FromSlash(e.Path))
					if err := copyFileVerifiedBuf(srcPath, dstPath, e.Executable, e.ToSHA256, e.ToSize, buf); err != nil {
						failed.Store(true)
						errOnce.Do(func() {
							firstErr = fmt.Errorf("copy %s from %s: %w", e.Path, e.FromPath, err)
						})
						return
					}
				}
			}()
		}
		wg.Wait()
		if firstErr != nil {
			return nil, firstErr
		}
	}

	// Pass 2: Stream payloads sequentially from tar.zst (OpAdd directly to file, OpPatch via temp patch file -> streaming Bspatch).
	patchScratchDir, err := os.MkdirTemp(tempBaseDir, "zan-zdelta-patch-*")
	if err != nil {
		return nil, err
	}
	defer os.RemoveAll(patchScratchDir)

	appliedPayloads := make(map[string]bool, len(byPayload))
	for {
		ph, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, fmt.Errorf("read delta payload: %w", err)
		}
		entry, ok := byPayload[ph.Name]
		if !ok {
			return nil, fmt.Errorf("unexpected payload entry %q in delta", ph.Name)
		}
		if ph.Size < 0 || ph.Size > maxPayloadFileSize {
			return nil, fmt.Errorf("payload %q size out of bounds: %d", ph.Name, ph.Size)
		}
		dstPath := filepath.Join(dstDir, filepath.FromSlash(entry.Path))
		if err := os.MkdirAll(filepath.Dir(dstPath), 0o755); err != nil {
			return nil, err
		}
		mode := os.FileMode(0o644)
		if entry.Executable {
			mode = 0o755
		}

		switch entry.Op {
		case OpAdd:
			if err := writeStreamVerified(tr, ph.Size, dstPath, mode, entry.ToSHA256, entry.ToSize); err != nil {
				return nil, fmt.Errorf("add %s: %w", entry.Path, err)
			}
		case OpPatch:
			// Spill compressed patch to scratch file so Bspatch can SectionRead the 3 streams in O(1) RAM.
			patchTmp := filepath.Join(patchScratchDir, "cur.zbsdiff")
			pf, err := os.OpenFile(patchTmp, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o600)
			if err != nil {
				return nil, err
			}
			_, copyErr := io.CopyN(pf, tr, ph.Size)
			closeErr := pf.Close()
			if copyErr != nil {
				return nil, copyErr
			}
			if closeErr != nil {
				return nil, closeErr
			}

			oldPath := filepath.Join(oldDir, filepath.FromSlash(entry.FromPath))
			if err := applyFilePatchVerified(oldPath, entry.FromSHA256, patchTmp, ph.Size, dstPath, mode, entry.ToSHA256, entry.ToSize); err != nil {
				_ = os.Remove(patchTmp)
				return nil, fmt.Errorf("patch %s: %w", entry.Path, err)
			}
			_ = os.Remove(patchTmp)
		default:
			return nil, fmt.Errorf("invalid payload op %q for %s", entry.Op, entry.Path)
		}
		appliedPayloads[ph.Name] = true
	}

	if len(appliedPayloads) != len(byPayload) {
		return nil, fmt.Errorf("delta missing %d payload entries", len(byPayload)-len(appliedPayloads))
	}

	// Final canonical treeSha256 verification across entire reconstructed tree (platform-aware for P0-2).
	actualTreeSHA, err := tree.HashDirForPlatform(dstDir, dm.Platform)
	if err != nil {
		return nil, fmt.Errorf("hash reconstructed tree: %w", err)
	}
	if actualTreeSHA != dm.ToTreeSHA256 {
		return nil, fmt.Errorf("reconstructed treeSha256 mismatch: got %s want %s", actualTreeSHA, dm.ToTreeSHA256)
	}
	return &dm, nil
}

func copyFileVerifiedBuf(srcPath, dstPath string, executable bool, expectedSHA string, expectedSize int64, buf []byte) error {
	sf, err := os.Open(srcPath)
	if err != nil {
		return err
	}
	defer sf.Close()
	mode := os.FileMode(0o644)
	if executable {
		mode = 0o755
	}
	df, err := os.OpenFile(dstPath, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, mode)
	if err != nil {
		return err
	}
	h := sha256.New()
	// Wrap *os.File as plain io.Reader so io.CopyBuffer uses our 256 KiB buf
	// instead of *os.File.WriteTo's internal 32 KiB allocation (Go 1.22+).
	n, copyErr := io.CopyBuffer(io.MultiWriter(df, h), struct{ io.Reader }{sf}, buf)
	closeErr := df.Close()
	if copyErr != nil {
		return copyErr
	}
	if closeErr != nil {
		return closeErr
	}
	if n != expectedSize {
		return fmt.Errorf("size mismatch: got %d want %d", n, expectedSize)
	}
	if got := hex.EncodeToString(h.Sum(nil)); got != expectedSHA {
		return fmt.Errorf("sha256 mismatch: got %s want %s", got, expectedSHA)
	}
	return nil
}

func writeStreamVerified(r io.Reader, limit int64, dstPath string, mode os.FileMode, expectedSHA string, expectedSize int64) error {
	df, err := os.OpenFile(dstPath, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, mode)
	if err != nil {
		return err
	}
	h := sha256.New()
	n, copyErr := io.CopyN(io.MultiWriter(df, h), r, limit)
	closeErr := df.Close()
	if copyErr != nil {
		return copyErr
	}
	if closeErr != nil {
		return closeErr
	}
	if n != expectedSize {
		return fmt.Errorf("size mismatch: got %d want %d", n, expectedSize)
	}
	if got := hex.EncodeToString(h.Sum(nil)); got != expectedSHA {
		return fmt.Errorf("sha256 mismatch: got %s want %s", got, expectedSHA)
	}
	return nil
}

func applyFilePatchVerified(oldPath, expectedOldSHA, patchPath string, patchSize int64, dstPath string, mode os.FileMode, expectedNewSHA string, expectedNewSize int64) error {
	if expectedOldSHA != "" {
		actualOldSHA, _, err := tree.HashFile(oldPath)
		if err != nil {
			return fmt.Errorf("hash base file: %w", err)
		}
		if actualOldSHA != expectedOldSHA {
			return fmt.Errorf("base file modified (sha256 %s != %s)", actualOldSHA, expectedOldSHA)
		}
	}
	oldF, err := os.Open(oldPath)
	if err != nil {
		return err
	}
	defer oldF.Close()
	oldSt, err := oldF.Stat()
	if err != nil {
		return err
	}
	patchF, err := os.Open(patchPath)
	if err != nil {
		return err
	}
	defer patchF.Close()

	dstF, err := os.OpenFile(dstPath, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, mode)
	if err != nil {
		return err
	}
	h := sha256.New()
	n, patchErr := BspatchExpected(oldF, oldSt.Size(), patchF, patchSize, io.MultiWriter(dstF, h), expectedNewSize)
	closeErr := dstF.Close()
	if patchErr != nil {
		return patchErr
	}
	if closeErr != nil {
		return closeErr
	}
	if n != expectedNewSize {
		return fmt.Errorf("patched size mismatch: got %d want %d", n, expectedNewSize)
	}
	if got := hex.EncodeToString(h.Sum(nil)); got != expectedNewSHA {
		return fmt.Errorf("patched sha256 mismatch: got %s want %s", got, expectedNewSHA)
	}
	return nil
}
