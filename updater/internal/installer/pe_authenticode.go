package installer

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"os"
)

// peSecurityDirectory is IMAGE_DIRECTORY_ENTRY_SECURITY, the Certificate Table.
const peSecurityDirectory = 4

// peHeader holds the two PE header fields that describe the whole file rather
// than the loaded image, and that an Authenticode signer therefore rewrites:
// CheckSum and the Certificate Table entry, whose "VirtualAddress" is a file
// offset to WIN_CERTIFICATE records appended after everything else.
type peHeader struct {
	headerEnd   int64 // end of the Certificate Table entry (or of NumberOfRvaAndSizes without one)
	checksumOff int64
	checksum    uint32
	certOff     uint32
	certSize    uint32
}

func (h peHeader) hasCertificateTable() bool { return h.certOff != 0 || h.certSize != 0 }

// readPEHeader parses r as a PE32/PE32+ file. ok is false when r is not one
// (a synthetic test stub, a truncated download); a file that announces itself
// as PE with headers that cannot be read is an error, never "not signed".
func readPEHeader(r io.ReaderAt, size int64) (hdr peHeader, ok bool, err error) {
	var dos [64]byte
	if size < int64(len(dos)) {
		return hdr, false, nil
	}
	if _, err := r.ReadAt(dos[:], 0); err != nil {
		return hdr, false, err
	}
	peOff := int64(binary.LittleEndian.Uint32(dos[0x3c:]))
	var sig [4]byte
	if dos[0] != 'M' || dos[1] != 'Z' || peOff+int64(len(sig)) > size {
		return hdr, false, nil
	}
	if _, err := r.ReadAt(sig[:], peOff); err != nil {
		return hdr, false, err
	}
	if string(sig[:]) != "PE\x00\x00" {
		return hdr, false, nil
	}

	// Signature (4) + COFF header (20), then the optional header up to and
	// including the Certificate Table entry of a PE32+ file (112 + 5*8).
	const coffEnd = 24
	head := make([]byte, coffEnd+112+(peSecurityDirectory+1)*8)
	if n := size - peOff; n < int64(len(head)) {
		head = head[:n]
	}
	if _, err := r.ReadAt(head, peOff); err != nil {
		return hdr, false, err
	}
	if len(head) < coffEnd+2 {
		return hdr, false, errors.New("truncated PE header")
	}
	var dirs int // offset of the data directories inside the optional header
	switch magic := binary.LittleEndian.Uint16(head[coffEnd:]); magic {
	case 0x10b:
		dirs = 96
	case 0x20b:
		dirs = 112
	default:
		return hdr, false, fmt.Errorf("unknown PE optional header magic %#x", magic)
	}
	optSize := int(binary.LittleEndian.Uint16(head[20:]))
	if optSize < dirs || len(head) < coffEnd+dirs {
		return hdr, false, errors.New("truncated PE optional header")
	}
	hdr.checksumOff = peOff + coffEnd + 64
	hdr.checksum = binary.LittleEndian.Uint32(head[coffEnd+64:])
	hdr.headerEnd = peOff + coffEnd + int64(dirs)
	if binary.LittleEndian.Uint32(head[coffEnd+dirs-4:]) <= peSecurityDirectory {
		return hdr, true, nil // no Certificate Table slot: this file cannot carry a signature
	}
	entry := coffEnd + dirs + peSecurityDirectory*8
	if optSize < dirs+(peSecurityDirectory+1)*8 || len(head) < entry+8 {
		return hdr, false, errors.New("truncated PE data directories")
	}
	hdr.certOff = binary.LittleEndian.Uint32(head[entry:])
	hdr.certSize = binary.LittleEndian.Uint32(head[entry+4:])
	hdr.headerEnd = peOff + int64(entry) + 8
	return hdr, true, nil
}

// validateCertificateTable accepts only the layout an Authenticode signer
// leaves behind: an 8-byte aligned table of well-formed WIN_CERTIFICATE records,
// each padded to 8 bytes, that ends exactly at the end of the file. Anything else (a dangling entry in
// a file cut short, bytes appended after the table, a half-written entry) is
// rejected rather than guessed at.
func validateCertificateTable(r io.ReaderAt, size int64, hdr peHeader) error {
	off, n := uint64(hdr.certOff), uint64(hdr.certSize)
	switch {
	case off == 0 || n == 0:
		return fmt.Errorf("half-set PE certificate table entry (offset=%d size=%d)", off, n)
	case off%8 != 0:
		return fmt.Errorf("PE certificate table offset %d is not 8-byte aligned", off)
	case n < 8:
		return fmt.Errorf("PE certificate table size %d is smaller than one WIN_CERTIFICATE header", n)
	case off+n != uint64(size):
		return fmt.Errorf("PE certificate table (offset=%d size=%d) does not end at the end of the file (%d bytes)", off, n, size)
	}
	var rec [8]byte
	for pos := uint64(0); pos < n; {
		if n-pos < uint64(len(rec)) {
			return fmt.Errorf("PE certificate table has %d stray bytes after its last record", n-pos)
		}
		if _, err := r.ReadAt(rec[:], int64(off+pos)); err != nil {
			return err
		}
		// WIN_CERTIFICATE.dwLength counts the header but not the padding that
		// rounds every record, the last one too, up to 8 bytes: the padded
		// records must fill the table exactly.
		length := uint64(binary.LittleEndian.Uint32(rec[:4]))
		padded := (length + 7) &^ 7
		if length < uint64(len(rec)) || padded > n-pos {
			return fmt.Errorf("WIN_CERTIFICATE at offset %d has an impossible dwLength %d (%d bytes left in the table)", off+pos, length, n-pos)
		}
		pos += padded
	}
	return nil
}

// authenticodeSigned reports whether r is a PE file with a certificate table,
// after checking that the table is one validateCertificateTable accepts. It
// says nothing about who signed the file or whether the signature verifies.
func authenticodeSigned(r io.ReaderAt, size int64) (bool, error) {
	hdr, isPE, err := readPEHeader(r, size)
	if err != nil || !isPE || !hdr.hasCertificateTable() {
		return false, err
	}
	if err := validateCertificateTable(r, size, hdr); err != nil {
		return false, err
	}
	return true, nil
}

func authenticodeSignedFile(path string) (bool, error) {
	f, err := os.Open(path)
	if err != nil {
		return false, err
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil {
		return false, err
	}
	return authenticodeSigned(f, st.Size())
}

// peChecksum computes the PE CheckSum of the first size bytes of r the way
// imagehlp's CheckSumMappedFile does: the 16-bit one's-complement sum of the
// file, its own CheckSum field read as zero, plus the file length.
func peChecksum(r io.Reader, size, checksumOff int64) (uint32, error) {
	buf := make([]byte, 64<<10)
	var sum uint64
	for pos := int64(0); pos < size; {
		chunk := buf[:min(int64(len(buf)), size-pos)]
		if _, err := io.ReadFull(r, chunk); err != nil {
			return 0, err
		}
		for i, b := range chunk {
			at := pos + int64(i)
			if at >= checksumOff && at < checksumOff+4 {
				continue
			}
			sum += uint64(b) << (8 * (at & 1))
		}
		pos += int64(len(chunk))
	}
	for sum>>16 != 0 {
		sum = sum&0xffff + sum>>16
	}
	return uint32(sum) + uint32(size), nil
}
