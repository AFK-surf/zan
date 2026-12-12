package installer

import (
	"archive/tar"
	"bytes"
	"crypto/sha256"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"

	"github.com/klauspost/compress/zstd"
)

// Where Uninstall.exe comes from.
//
// An unsigned installer cuts its own stub [0..UIOffset] out of itself: those
// bytes are the complete zan-setup.exe it was packed from. Its payload is the
// application and nothing else, so a file in it that happens to be called
// Uninstall.exe stays in app-<version> like every other: the updater takes
// that directory's tree hash as its delta base.
//
// Signing ends the cut. The signer rewrites two header fields inside the stub
// (CheckSum, and the Certificate Table entry, which now points at a table
// behind the payload), so the cut would give a file whose header points past
// its own end, and which could not carry a signature anyway. A signed
// installer therefore has to ship a complete, separately signed Uninstall.exe
// at the root of its payload, which is installed as it is and taken out of
// app-<version>. One that does not is refused, not repaired: clearing the two
// fields would install a file that nobody built and nobody signed, from an
// installer whose publisher signs everything else.
//
// uninstallerSource is that decision, the same for WriteVersionedInstall and
// VerifySFX: whether Uninstall.exe comes from the payload, or an error when
// neither the payload's file nor the stub may be installed as one.
// ownUninstaller says whether the payload carries a root Uninstall.exe and
// whether that file is signed; it is asked only for a signed installer.
func uninstallerSource(exePath string, tr Trailer, installerSigned bool, ownUninstaller func() (present, signed bool, err error)) (bool, error) {
	if !installerSigned {
		return false, checkStubIntact(exePath, tr)
	}
	present, signed, err := ownUninstaller()
	switch {
	case err != nil:
		return false, err
	case !present:
		return false, fmt.Errorf("this Authenticode-signed installer carries no %s of its own; refusing to cut an unsigned one out of a signed file", UninstallerName)
	case !signed:
		return false, fmt.Errorf("this Authenticode-signed installer carries an unsigned %s", UninstallerName)
	}
	return true, nil
}

// payloadUninstaller is uninstallerSource for the payload extracted into stageDir.
func payloadUninstaller(exePath string, tr Trailer, stageDir string) (bool, error) {
	installerSigned, err := authenticodeSignedFile(exePath)
	if err != nil {
		return false, err
	}
	return uninstallerSource(exePath, tr, installerSigned, func() (bool, bool, error) {
		own := filepath.Join(stageDir, UninstallerName)
		st, err := os.Lstat(own)
		if errors.Is(err, os.ErrNotExist) {
			return false, false, nil
		}
		if err != nil {
			return false, false, err
		}
		if !st.Mode().IsRegular() {
			return false, false, fmt.Errorf("payload %s is not a regular file", UninstallerName)
		}
		signed, err := authenticodeSignedFile(own)
		if err != nil {
			return false, false, fmt.Errorf("payload %s: %w", UninstallerName, err)
		}
		return true, signed, nil
	})
}

// PayloadUninstaller is payloadUninstaller for an installer that lays the
// payload out itself: true means stageDir's root Uninstall.exe is the one to
// install, false that the stub [0..UIOffset] of exePath is.
func PayloadUninstaller(exePath string, tr Trailer, stageDir string) (bool, error) {
	return payloadUninstaller(exePath, tr, stageDir)
}

// checkStubIntact is the last check before an unsigned installer's stub is cut
// out as Uninstall.exe: a CheckSum, the one other header field that describes
// the whole file, must be unset (as the Go linker leaves it) or that of the
// stub alone. Anything else was written after packing by a tool that saw the
// installer, not the stub.
func checkStubIntact(exePath string, tr Trailer) error {
	f, err := os.Open(exePath)
	if err != nil {
		return err
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil {
		return err
	}
	hdr, isPE, err := readPEHeader(f, st.Size())
	if err != nil || !isPE {
		return err
	}
	stubSize := int64(tr.UIOffset)
	if stubSize < hdr.headerEnd || stubSize > st.Size() {
		return errors.New("installer stub does not hold its own PE header")
	}
	if hdr.checksum == 0 {
		return nil
	}
	sum, err := peChecksum(io.NewSectionReader(f, 0, stubSize), stubSize, hdr.checksumOff)
	if err != nil {
		return err
	}
	if sum != hdr.checksum {
		return fmt.Errorf("installer PE CheckSum %#x is not that of its stub (%#x): the file was rewritten after packing; refusing to cut %s out of it",
			hdr.checksum, sum, UninstallerName)
	}
	return nil
}

// SFXReport is what VerifySFX found in a packed installer.
type SFXReport struct {
	Trailer        Trailer
	Signed         bool // the installer carries an Authenticode certificate table
	OwnUninstaller bool // Uninstall.exe will be the payload's signed file, not the installer's stub
}

// VerifySFX re-reads a packed installer without writing anything: the trailer
// as the stub will find it (in front of a signature, if there is one), the
// SHA-256 of the embedded UI and of the payload, the payload's declared size,
// and where Uninstall.exe will come from, decided by the uninstallerSource the
// install uses. Packaging runs it on the finished installer, so a signature
// the stub cannot read past, a signed installer without a signed uninstaller,
// or a stub that may no longer be cut out, fails the build instead of the
// install. It
// does not extract the payload: what ExtractPayload refuses in an archive
// (unsafe paths, entries that are not files) is PackSFX's to keep out.
func VerifySFX(exePath string) (SFXReport, error) {
	var rep SFXReport
	tr, err := ReadTrailer(exePath)
	if err != nil {
		return rep, err
	}
	rep.Trailer = tr
	f, err := os.Open(exePath)
	if err != nil {
		return rep, err
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil {
		return rep, err
	}
	if rep.Signed, err = authenticodeSigned(f, st.Size()); err != nil {
		return rep, err
	}

	if tr.UISize > 0 {
		uiHasher := sha256.New()
		if _, err := io.Copy(uiHasher, io.NewSectionReader(f, int64(tr.UIOffset), int64(tr.UISize))); err != nil {
			return rep, err
		}
		if got := uiHasher.Sum(nil); !bytes.Equal(got, tr.UISHA256[:]) {
			return rep, fmt.Errorf("embedded UI SHA-256 mismatch: expected %x, got %x", tr.UISHA256, got)
		}
	}

	hasher := sha256.New()
	tee := io.TeeReader(io.NewSectionReader(f, int64(tr.PayloadOffset), int64(tr.PayloadSize)), hasher)
	zr, err := zstd.NewReader(tee)
	if err != nil {
		return rep, err
	}
	defer zr.Close()
	entries := tar.NewReader(zr)
	var total uint64
	var own struct {
		present, signed bool
		err             error
	}
	for {
		hdr, err := entries.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return rep, fmt.Errorf("read payload tar: %w", err)
		}
		if hdr.Typeflag != tar.TypeReg {
			continue
		}
		total += uint64(hdr.Size)
		// Only a signed installer looks at its payload's Uninstall.exe; it will
		// find it on Windows, where names ignore case.
		if !rep.Signed || !strings.EqualFold(hdr.Name, UninstallerName) {
			continue
		}
		if uint64(hdr.Size) > maxUninstallerBytes {
			return rep, fmt.Errorf("payload %s size out of bounds: %d", UninstallerName, hdr.Size)
		}
		raw, err := io.ReadAll(entries)
		if err != nil {
			return rep, fmt.Errorf("read payload %s: %w", UninstallerName, err)
		}
		own.present = true
		if own.signed, err = authenticodeSigned(bytes.NewReader(raw), int64(len(raw))); err != nil {
			own.err = fmt.Errorf("payload %s: %w", UninstallerName, err)
		}
	}
	if _, err := io.Copy(io.Discard, tee); err != nil {
		return rep, err
	}
	if got := hasher.Sum(nil); !bytes.Equal(got, tr.PayloadSHA256[:]) {
		return rep, fmt.Errorf("payload SHA-256 mismatch: expected %x, got %x", tr.PayloadSHA256, got)
	}
	if total != tr.UncompressedSize {
		return rep, fmt.Errorf("payload uncompressed size mismatch: archive holds %d, trailer declared %d", total, tr.UncompressedSize)
	}
	rep.OwnUninstaller, err = uninstallerSource(exePath, tr, rep.Signed, func() (bool, bool, error) {
		return own.present, own.signed, own.err
	})
	return rep, err
}
