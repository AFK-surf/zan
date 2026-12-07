package delta

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"hash/fnv"
	"io"

	"github.com/klauspost/compress/zstd"
)

const (
	bsdiffMagic     = "ZBSDIFF1"
	bsdiffHeaderLen = 32
	patchChunkSize  = 256 * 1024
	oldCacheBlkBits = 16
	oldCacheBlkSize = 1 << oldCacheBlkBits // 64 KiB aligned blocks
	oldCacheSlots   = 512                  // 32 MiB cap (2x maxSuffixWindow -> ~100% hit rate)
	cdcAvgChunkHint = 16 * 1024            // initial map capacity hint (~16 KiB average CDC chunk)
	cdcMinChunk     = 4 * 1024
	cdcMaxChunk     = 64 * 1024
	cdcMask         = uint64(0x00003fff00000000) // ~16 KiB average chunk (14 bits in upper half of Gear hash)
	cdcMaxHits      = 4
	// maxSuffixWindow caps each qsufsort slice on huge binaries (~464 MB Chromium Framework)
	// so suffix-array memory stays bounded per window (total release-tool peak RSS ~3.5 GB
	// including old/new buffers and zstd encoder) instead of suffix-sorting the full binary.
	maxSuffixWindow = 16 * 1024 * 1024
	subNewChunkMax  = 8 * 1024 * 1024
	subOldMargin    = 4 * 1024 * 1024
)

var gearTable = func() [256]uint64 {
	// Deterministic SplitMix64 table for content-defined chunking (CDC).
	var tbl [256]uint64
	z := uint64(0x9e3779b97f4a7c15)
	for i := range tbl {
		z += 0x9e3779b97f4a7c15
		x := z
		x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9
		x = (x ^ (x >> 27)) * 0x94d049bb133111eb
		tbl[i] = x ^ (x >> 31)
	}
	return tbl
}()

type cdcChunkHit struct {
	off int
	ln  int
}

func nextCDCCut(data []byte, start int) int {
	rem := len(data) - start
	if rem <= cdcMinChunk {
		return len(data)
	}
	limit := start + cdcMaxChunk
	if limit > len(data) {
		limit = len(data)
	}
	var fp uint64
	i := start + cdcMinChunk
	// Seed Gear rolling state with the 64 bytes leading into cdcMinChunk so
	// boundary decisions are content-defined even right at cdcMinChunk.
	seedStart := i - 64
	if seedStart < start {
		seedStart = start
	}
	for j := seedStart; j < i; j++ {
		fp = (fp << 1) + gearTable[data[j]]
	}
	for ; i < limit; i++ {
		fp = (fp << 1) + gearTable[data[i]]
		if (fp & cdcMask) == 0 {
			return i + 1
		}
	}
	return limit
}

type oldCacheSlot struct {
	blk   int64
	n     int
	valid bool
	data  []byte
}

// cachedReaderAt wraps an io.ReaderAt with a lazily-allocated direct-mapped
// 64 KiB block cache (up to 32 MiB total). Because Bsdiff partitions diffs into
// 16 MiB suffix windows, bspatch's forward/backward seeks stay inside the cache
// so each block of oldFile is pread(2)'d at most once while keeping memory O(1).
type cachedReaderAt struct {
	r     io.ReaderAt
	slots [oldCacheSlots]oldCacheSlot
}

func newCachedReaderAt(r io.ReaderAt) *cachedReaderAt {
	return &cachedReaderAt{r: r}
}

func (c *cachedReaderAt) ReadAt(p []byte, off int64) (int, error) {
	if off < 0 {
		return 0, errors.New("cachedReaderAt: negative offset")
	}
	total := 0
	for len(p) > 0 {
		blk := off >> oldCacheBlkBits
		blkOff := int(off & (oldCacheBlkSize - 1))
		slot := &c.slots[uint64(blk)&(oldCacheSlots-1)]
		if !slot.valid || slot.blk != blk {
			if slot.data == nil {
				slot.data = make([]byte, oldCacheBlkSize)
			}
			n, err := c.r.ReadAt(slot.data, blk<<oldCacheBlkBits)
			if err != nil && err != io.EOF {
				slot.valid = false
				return total, err
			}
			slot.blk = blk
			slot.n = n
			slot.valid = true
		}
		if blkOff >= slot.n {
			return total, io.EOF
		}
		avail := slot.n - blkOff
		if avail > len(p) {
			avail = len(p)
		}
		copy(p[:avail], slot.data[blkOff:blkOff+avail])
		p = p[avail:]
		off += int64(avail)
		total += avail
	}
	return total, nil
}

type ctrlTuple struct {
	addLen    int64
	copyLen   int64
	seekDelta int64
}

// Bsdiff computes a ZBSDIFF1 binary delta transforming oldBytes into newBytes and writes it to w.
// It uses a fast block-anchor pass for unchanged regions (critical for re-signed Mach-O / PE binaries)
// combined with qsufsort-based byte-subtraction bsdiff on changed windows.
func Bsdiff(oldBytes, newBytes []byte, w io.Writer) error {
	var (
		ctrlBuf  bytes.Buffer
		diffBuf  bytes.Buffer
		extraBuf bytes.Buffer
	)

	if err := encodeDeltaStreams(oldBytes, newBytes, &ctrlBuf, &diffBuf, &extraBuf); err != nil {
		return err
	}

	ctrlZst, err := zstdCompress(ctrlBuf.Bytes())
	if err != nil {
		return err
	}
	diffZst, err := zstdCompress(diffBuf.Bytes())
	if err != nil {
		return err
	}
	extraZst, err := zstdCompress(extraBuf.Bytes())
	if err != nil {
		return err
	}

	var hdr [bsdiffHeaderLen]byte
	copy(hdr[0:8], bsdiffMagic)
	binary.LittleEndian.PutUint64(hdr[8:16], uint64(len(newBytes)))
	binary.LittleEndian.PutUint64(hdr[16:24], uint64(len(ctrlZst)))
	binary.LittleEndian.PutUint64(hdr[24:32], uint64(len(diffZst)))

	if _, err := w.Write(hdr[:]); err != nil {
		return err
	}
	if _, err := w.Write(ctrlZst); err != nil {
		return err
	}
	if _, err := w.Write(diffZst); err != nil {
		return err
	}
	if _, err := w.Write(extraZst); err != nil {
		return err
	}
	return nil
}

// zstdCompress compresses a ZBSDIFF1 substream with SpeedBestCompression.
// On real Chromium Framework deltas (e.g. 0.3.2 -> 0.3.3 darwin-arm64) this saves
// ~3.35 MB (-17%) over SpeedDefault at ~1.5x generation CPU while keeping decoder
// window size (8 MiB) and client apply-delta RAM unchanged. On synthetic sparse
// diff streams it can occasionally be slightly larger than SpeedDefault, which is
// an acceptable tradeoff for real binary release deltas.
func zstdCompress(src []byte) ([]byte, error) {
	enc, err := zstd.NewWriter(nil, zstd.WithEncoderLevel(zstd.SpeedBestCompression), zstd.WithEncoderConcurrency(1))
	if err != nil {
		return nil, err
	}
	defer enc.Close()
	return enc.EncodeAll(src, make([]byte, 0, len(src)/2+64)), nil
}

func writeCtrl(w *bytes.Buffer, addLen, copyLen, seekDelta int64) {
	var b [24]byte
	binary.LittleEndian.PutUint64(b[0:8], uint64(addLen))
	binary.LittleEndian.PutUint64(b[8:16], uint64(copyLen))
	binary.LittleEndian.PutUint64(b[16:24], uint64(seekDelta))
	w.Write(b[:])
}

func hashBlock(b []byte) uint64 {
	h := fnv.New64a()
	_, _ = h.Write(b)
	return h.Sum64()
}

// encodeDeltaStreams finds identical content-defined (Gear CDC) runs in O(N) time
// regardless of arbitrary byte shifts and emits zero-diff instructions for them,
// delegating changed gaps to symmetric-window suffix-array bsdiff.
func encodeDeltaStreams(oldBytes, newBytes []byte, ctrlBuf, diffBuf, extraBuf *bytes.Buffer) error {
	if len(newBytes) == 0 {
		return nil
	}
	if len(oldBytes) == 0 {
		writeCtrl(ctrlBuf, 0, int64(len(newBytes)), 0)
		extraBuf.Write(newBytes)
		return nil
	}

	// Small files go straight to exact suffix-array bsdiff.
	if len(oldBytes) <= maxSuffixWindow && len(newBytes) <= maxSuffixWindow {
		bsdiffWindow(oldBytes, newBytes, 0, ctrlBuf, diffBuf, extraBuf)
		return nil
	}

	// Build content-defined (Gear CDC) chunk index over oldBytes so arbitrary
	// non-aligned linker shifts still hit identical anchors.
	oldIdx := make(map[uint64][]cdcChunkHit, len(oldBytes)/cdcAvgChunkHint+1)
	for pos := 0; pos < len(oldBytes); {
		cut := nextCDCCut(oldBytes, pos)
		ln := cut - pos
		if ln >= cdcMinChunk {
			h := hashBlock(oldBytes[pos:cut])
			hits := oldIdx[h]
			if len(hits) < cdcMaxHits {
				oldIdx[h] = append(hits, cdcChunkHit{off: pos, ln: ln})
			}
		}
		pos = cut
	}

	// Track our current virtual oldPos in the bspatch decoder state.
	var decoderOldPos int64
	newPos := 0
	gapNewStart := 0
	gapOldHint := 0

	flushGap := func(gapNewEnd, nextOldPos int) {
		if gapNewEnd <= gapNewStart {
			return
		}
		newSlice := newBytes[gapNewStart:gapNewEnd]
		// Select a bounded window around gapOldHint..nextOldPos in oldBytes.
		oldStart := gapOldHint
		if oldStart < 0 {
			oldStart = 0
		}
		if oldStart > len(oldBytes) {
			oldStart = len(oldBytes)
		}
		oldEnd := nextOldPos
		if oldEnd < oldStart {
			oldEnd = oldStart + len(newSlice)
		}
		if oldEnd > len(oldBytes) {
			oldEnd = len(oldBytes)
		}
		oldSpan := oldEnd - oldStart

		// If oldBytes is already exhausted at EOF, skip suffix-sorting the tail repeatedly
		// and emit pure extra bytes directly (matches O(N) fast path for pure appends).
		if oldSpan == 0 && oldStart >= len(oldBytes) {
			writeCtrl(ctrlBuf, 0, int64(len(newSlice)), 0)
			extraBuf.Write(newSlice)
			return
		}

		// Sub-chunk into 8 MiB new slices with symmetric +-4 MiB old search margin
		// (keeping total old window <= 16 MiB = maxSuffixWindow so RAM stays bounded
		// while capturing both positive and negative linker shifts up to 4 MiB).
		subNewOff := 0
		for subNewOff < len(newSlice) {
			subNewLen := len(newSlice) - subNewOff
			if subNewLen > subNewChunkMax {
				subNewLen = subNewChunkMax
			}
			mappedOld := oldStart
			if oldSpan > 0 && len(newSlice) > 0 {
				mappedOld = oldStart + int(int64(subNewOff)*int64(oldSpan)/int64(len(newSlice)))
			}
			subOldStart := mappedOld - subOldMargin
			if subOldStart < 0 {
				subOldStart = 0
			}
			if subOldStart > len(oldBytes) {
				subOldStart = len(oldBytes)
			}
			subOldEnd := mappedOld + subNewLen + subOldMargin
			if subOldEnd > len(oldBytes) {
				subOldEnd = len(oldBytes)
			}
			if subOldEnd-subOldStart > maxSuffixWindow {
				subOldEnd = subOldStart + maxSuffixWindow
			}

			// Seek decoderOldPos to subOldStart.
			if decoderOldPos != int64(subOldStart) {
				writeCtrl(ctrlBuf, 0, 0, int64(subOldStart)-decoderOldPos)
				decoderOldPos = int64(subOldStart)
			}
			endRel := bsdiffWindow(
				oldBytes[subOldStart:subOldEnd],
				newSlice[subNewOff:subNewOff+subNewLen],
				0,
				ctrlBuf, diffBuf, extraBuf,
			)
			decoderOldPos = int64(subOldStart) + endRel
			subNewOff += subNewLen
		}
	}

	for newPos < len(newBytes) {
		cut := nextCDCCut(newBytes, newPos)
		ln := cut - newPos
		if ln < cdcMinChunk {
			newPos = cut
			continue
		}
		h := hashBlock(newBytes[newPos:cut])
		hits := oldIdx[h]
		oldMatch := -1
		bestDist := int(^uint(0) >> 1)
		for _, hit := range hits {
			if hit.ln != ln {
				continue
			}
			if !bytes.Equal(oldBytes[hit.off:hit.off+ln], newBytes[newPos:cut]) {
				continue
			}
			dist := hit.off - gapOldHint
			if dist < 0 {
				dist = -dist
			}
			if dist < bestDist {
				bestDist = dist
				oldMatch = hit.off
			}
		}
		if oldMatch < 0 {
			newPos = cut
			continue
		}

		// Extend match backward and forward byte-by-byte.
		matchNewStart := newPos
		matchOldStart := oldMatch
		for matchNewStart > gapNewStart && matchOldStart > 0 &&
			newBytes[matchNewStart-1] == oldBytes[matchOldStart-1] {
			matchNewStart--
			matchOldStart--
		}
		matchNewEnd := cut
		matchOldEnd := oldMatch + ln
		for matchNewEnd < len(newBytes) && matchOldEnd < len(oldBytes) &&
			newBytes[matchNewEnd] == oldBytes[matchOldEnd] {
			matchNewEnd++
			matchOldEnd++
		}

		// Flush any gap before this identical run.
		flushGap(matchNewStart, matchOldStart)

		// Emit exact zero-diff run.
		runLen := int64(matchNewEnd - matchNewStart)
		if decoderOldPos != int64(matchOldStart) {
			writeCtrl(ctrlBuf, 0, 0, int64(matchOldStart)-decoderOldPos)
			decoderOldPos = int64(matchOldStart)
		}
		writeCtrl(ctrlBuf, runLen, 0, 0)
		writeZeroes(diffBuf, runLen)
		decoderOldPos += runLen

		newPos = matchNewEnd
		gapNewStart = matchNewEnd
		gapOldHint = matchOldEnd
	}

	flushGap(len(newBytes), len(oldBytes))
	return nil
}

var zeroChunk [patchChunkSize]byte

func writeZeroes(w *bytes.Buffer, n int64) {
	for n > 0 {
		step := int64(len(zeroChunk))
		if step > n {
			step = n
		}
		w.Write(zeroChunk[:step])
		n -= step
	}
}

// bsdiffWindow runs Colin Percival's exact qsufsort + bsdiff encoder on a single window,
// returning the final relative oldPos left in the decoder.
func bsdiffWindow(oldBytes, newBytes []byte, startOldPos int64, ctrlBuf, diffBuf, extraBuf *bytes.Buffer) int64 {
	oldSize := len(oldBytes)
	newSize := len(newBytes)
	if newSize == 0 {
		return startOldPos
	}
	if oldSize == 0 {
		writeCtrl(ctrlBuf, 0, int64(newSize), 0)
		extraBuf.Write(newBytes)
		return startOldPos
	}

	I := qsufsort(oldBytes)

	var (
		scan, pos, length int
		lastScan, lastPos int
		lastOffset        int
		decoderOldPos     = startOldPos
	)

	for scan < newSize {
		oldScore := 0
		scan += length
		for scsc := scan; scan < newSize; scan++ {
			length, pos = searchSA(I, oldBytes, newBytes[scan:])
			for ; scsc < scan+length; scsc++ {
				if scsc+lastOffset < oldSize && oldBytes[scsc+lastOffset] == newBytes[scsc] {
					oldScore++
				}
			}
			if (length == oldScore && length != 0) || length > oldScore+8 {
				break
			}
			if scan+lastOffset < oldSize && oldBytes[scan+lastOffset] == newBytes[scan] {
				oldScore--
			}
		}

		if length != oldScore || scan == newSize {
			s, Sf, lenf := 0, 0, 0
			for i := 0; lastScan+i < scan && lastPos+i < oldSize; {
				if oldBytes[lastPos+i] == newBytes[lastScan+i] {
					s++
				}
				i++
				if s*2-i > Sf*2-lenf {
					Sf = s
					lenf = i
				}
			}

			lenb := 0
			if scan < newSize {
				s, Sb := 0, 0
				for i := 1; scan >= lastScan+i && pos >= i; i++ {
					if oldBytes[pos-i] == newBytes[scan-i] {
						s++
					}
					if s*2-i > Sb*2-lenb {
						Sb = s
						lenb = i
					}
				}
			}

			if lastScan+lenf > scan-lenb {
				overlap := (lastScan + lenf) - (scan - lenb)
				s, Ss, lens := 0, 0, 0
				for i := 0; i < overlap; i++ {
					if newBytes[lastScan+lenf-overlap+i] == oldBytes[lastPos+lenf-overlap+i] {
						s++
					}
					if newBytes[scan-lenb+i] == oldBytes[pos-lenb+i] {
						s--
					}
					if s > Ss {
						Ss = s
						lens = i + 1
					}
				}
				lenf += lens - overlap
				lenb -= lens
			}

			addLen := int64(lenf)
			copyLen := int64((scan - lenb) - (lastScan + lenf))
			targetOldAfter := int64(pos - lenb)

			// Ensure decoderOldPos aligns with lastPos before applying addLen.
			if decoderOldPos != int64(lastPos) {
				writeCtrl(ctrlBuf, 0, 0, int64(lastPos)-decoderOldPos)
				decoderOldPos = int64(lastPos)
			}
			seekDelta := targetOldAfter - (int64(lastPos) + addLen)
			writeCtrl(ctrlBuf, addLen, copyLen, seekDelta)

			for i := 0; i < lenf; i++ {
				diffBuf.WriteByte(newBytes[lastScan+i] - oldBytes[lastPos+i])
			}
			if copyLen > 0 {
				extraBuf.Write(newBytes[lastScan+lenf : scan-lenb])
			}

			decoderOldPos = targetOldAfter
			lastScan = scan - lenb
			lastPos = pos - lenb
			lastOffset = pos - scan
		}
	}
	return decoderOldPos
}

// qsufsort constructs the suffix array I (length len(old)+1) using Larsson-Sadakane qsufsort.
func qsufsort(old []byte) []int32 {
	n := len(old)
	I := make([]int32, n+1)
	V := make([]int32, n+1)
	var buckets [256]int32

	for _, b := range old {
		buckets[b]++
	}
	for i := 1; i < 256; i++ {
		buckets[i] += buckets[i-1]
	}
	for i := 255; i > 0; i-- {
		buckets[i] = buckets[i-1]
	}
	buckets[0] = 0

	for i, b := range old {
		buckets[b]++
		I[buckets[b]] = int32(i)
	}
	I[0] = int32(n)
	for i, b := range old {
		V[i] = buckets[b]
	}
	V[n] = 0

	for i := 1; i < 256; i++ {
		if buckets[i] == buckets[i-1]+1 {
			I[buckets[i]] = -1
		}
	}
	I[0] = -1

	for h := int32(1); I[0] != -int32(n+1); h += h {
		var length int32
		var i int32
		for i < int32(n+1) {
			if I[i] < 0 {
				length -= I[i]
				i -= I[i]
			} else {
				if length != 0 {
					I[i-length] = -length
				}
				length = V[I[i]] + 1 - i
				splitSA(I, V, i, length, h)
				i += length
				length = 0
			}
		}
		if length != 0 {
			I[i-length] = -length
		}
	}

	for i := int32(0); i < int32(n+1); i++ {
		I[V[i]] = i
	}
	return I
}

func splitSA(I, V []int32, start, length, h int32) {
	if length < 16 {
		for k := start; k < start+length; {
			j := int32(1)
			x := V[I[k]+h]
			for i := int32(1); k+i < start+length; i++ {
				if V[I[k+i]+h] < x {
					x = V[I[k+i]+h]
					j = 0
				}
				if V[I[k+i]+h] == x {
					I[k+j], I[k+i] = I[k+i], I[k+j]
					j++
				}
			}
			for i := int32(0); i < j; i++ {
				V[I[k+i]] = k + j - 1
			}
			if j == 1 {
				I[k] = -1
			}
			k += j
		}
		return
	}

	x := V[I[start+length/2]+h]
	var jj, kk int32
	for i := start; i < start+length; i++ {
		if V[I[i]+h] < x {
			jj++
		}
		if V[I[i]+h] == x {
			kk++
		}
	}
	jj += start
	kk += jj

	i := start
	j := int32(0)
	k := int32(0)
	for i < jj {
		if V[I[i]+h] < x {
			i++
		} else if V[I[i]+h] == x {
			I[i], I[jj+j] = I[jj+j], I[i]
			j++
		} else {
			I[i], I[kk+k] = I[kk+k], I[i]
			k++
		}
	}
	for jj+j < kk {
		if V[I[jj+j]+h] == x {
			j++
		} else {
			I[jj+j], I[kk+k] = I[kk+k], I[jj+j]
			k++
		}
	}

	if jj > start {
		splitSA(I, V, start, jj-start, h)
	}
	for i = 0; i < kk-jj; i++ {
		V[I[jj+i]] = kk - 1
	}
	if jj == kk-1 {
		I[jj] = -1
	}
	if start+length > kk {
		splitSA(I, V, kk, start+length-kk, h)
	}
}

func matchLen(a, b []byte) int {
	n := len(a)
	if len(b) < n {
		n = len(b)
	}
	i := 0
	for i < n && a[i] == b[i] {
		i++
	}
	return i
}

func searchSA(I []int32, oldBytes, target []byte) (int, int) {
	st := 0
	en := len(oldBytes)
	for en-st >= 2 {
		mid := st + (en-st)/2
		off := int(I[mid])
		cmpLen := len(oldBytes) - off
		if len(target) < cmpLen {
			cmpLen = len(target)
		}
		if bytes.Compare(oldBytes[off:off+cmpLen], target[:cmpLen]) < 0 {
			st = mid
		} else {
			en = mid
		}
	}
	x := matchLen(oldBytes[I[st]:], target)
	y := matchLen(oldBytes[I[en]:], target)
	if x > y {
		return x, int(I[st])
	}
	return y, int(I[en])
}

// Bspatch applies a ZBSDIFF1 patch in strict streaming mode using bounded O(1) memory
// (~44 MB peak, including up to 32 MiB of lazily-allocated 64 KiB read-cache blocks),
// reading oldFile via io.ReaderAt and writing reconstructed bytes directly to out.
func Bspatch(oldFile io.ReaderAt, oldSize int64, patchFile io.ReaderAt, patchSize int64, out io.Writer) (int64, error) {
	return BspatchExpected(oldFile, oldSize, patchFile, patchSize, out, -1)
}

// BspatchExpected applies a ZBSDIFF1 patch and, when expectedNewSize >= 0, enforces
// header.newSize == expectedNewSize before decoding any stream (prevents zip-bomb/overflow).
func BspatchExpected(oldFile io.ReaderAt, oldSize int64, patchFile io.ReaderAt, patchSize int64, out io.Writer, expectedNewSize int64) (int64, error) {
	if patchSize < bsdiffHeaderLen {
		return 0, errors.New("corrupt zbsdiff: truncated header")
	}
	var hdr [bsdiffHeaderLen]byte
	if _, err := patchFile.ReadAt(hdr[:], 0); err != nil {
		return 0, err
	}
	if string(hdr[0:8]) != bsdiffMagic {
		return 0, fmt.Errorf("corrupt zbsdiff: invalid magic %q", string(hdr[0:8]))
	}
	newSize := int64(binary.LittleEndian.Uint64(hdr[8:16]))
	ctrlLen := int64(binary.LittleEndian.Uint64(hdr[16:24]))
	diffLen := int64(binary.LittleEndian.Uint64(hdr[24:32]))
	if newSize < 0 || ctrlLen < 0 || diffLen < 0 || ctrlLen > patchSize-bsdiffHeaderLen || diffLen > patchSize-bsdiffHeaderLen-ctrlLen {
		return 0, errors.New("corrupt zbsdiff: invalid section lengths")
	}
	if expectedNewSize >= 0 && newSize != expectedNewSize {
		return 0, fmt.Errorf("corrupt zbsdiff: header newSize %d != expected %d", newSize, expectedNewSize)
	}
	extraLen := patchSize - bsdiffHeaderLen - ctrlLen - diffLen

	ctrlSec := io.NewSectionReader(patchFile, bsdiffHeaderLen, ctrlLen)
	diffSec := io.NewSectionReader(patchFile, bsdiffHeaderLen+ctrlLen, diffLen)
	extraSec := io.NewSectionReader(patchFile, bsdiffHeaderLen+ctrlLen+diffLen, extraLen)

	ctrlZ, err := zstd.NewReader(ctrlSec, zstd.WithDecoderConcurrency(1))
	if err != nil {
		return 0, err
	}
	defer ctrlZ.Close()
	diffZ, err := zstd.NewReader(diffSec, zstd.WithDecoderConcurrency(1))
	if err != nil {
		return 0, err
	}
	defer diffZ.Close()
	extraZ, err := zstd.NewReader(extraSec, zstd.WithDecoderConcurrency(1))
	if err != nil {
		return 0, err
	}
	defer extraZ.Close()

	ctrlR := bufio.NewReaderSize(ctrlZ, patchChunkSize)
	diffR := bufio.NewReaderSize(diffZ, patchChunkSize)
	extraR := bufio.NewReaderSize(extraZ, patchChunkSize)
	bw := bufio.NewWriterSize(out, patchChunkSize)
	cachedOld := newCachedReaderAt(oldFile)

	diffChunk := make([]byte, patchChunkSize)
	oldChunk := make([]byte, patchChunkSize)

	var (
		oldPos  int64
		newPos  int64
		ctrlRaw [24]byte
	)

	for newPos < newSize {
		if _, err := io.ReadFull(ctrlR, ctrlRaw[:]); err != nil {
			return newPos, fmt.Errorf("corrupt zbsdiff ctrl stream: %w", err)
		}
		addLen := int64(binary.LittleEndian.Uint64(ctrlRaw[0:8]))
		copyLen := int64(binary.LittleEndian.Uint64(ctrlRaw[8:16]))
		seekDelta := int64(binary.LittleEndian.Uint64(ctrlRaw[16:24]))

		// Overflow-safe bounds check (never add addLen+copyLen before subtracting from remaining).
		remaining := newSize - newPos
		if addLen < 0 || copyLen < 0 || addLen > remaining || copyLen > remaining-addLen {
			return newPos, errors.New("corrupt zbsdiff: out-of-bounds ctrl lengths")
		}

		rem := addLen
		for rem > 0 {
			step := int64(len(diffChunk))
			if step > rem {
				step = rem
			}
			buf := diffChunk[:step]
			if _, err := io.ReadFull(diffR, buf); err != nil {
				return newPos, fmt.Errorf("corrupt zbsdiff diff stream: %w", err)
			}
			// Add corresponding bytes from oldFile where oldPos+i is within [0, oldSize).
			if oldPos < oldSize && oldPos+step > 0 {
				overlapStart := int64(0)
				if oldPos < 0 {
					overlapStart = -oldPos
				}
				overlapEnd := step
				if oldPos+overlapEnd > oldSize {
					overlapEnd = oldSize - oldPos
				}
				nRead := overlapEnd - overlapStart
				ob := oldChunk[:nRead]
				if _, err := cachedOld.ReadAt(ob, oldPos+overlapStart); err != nil && err != io.EOF {
					return newPos, fmt.Errorf("read old file at %d: %w", oldPos+overlapStart, err)
				}
				for i := int64(0); i < nRead; i++ {
					buf[overlapStart+i] += ob[i]
				}
			}
			if _, err := bw.Write(buf); err != nil {
				return newPos, err
			}
			oldPos += step
			newPos += step
			rem -= step
		}

		if copyLen > 0 {
			if _, err := io.CopyN(bw, extraR, copyLen); err != nil {
				return newPos, fmt.Errorf("corrupt zbsdiff extra stream: %w", err)
			}
			newPos += copyLen
		}
		oldPos += seekDelta
	}

	if err := bw.Flush(); err != nil {
		return newPos, err
	}
	return newPos, nil
}
