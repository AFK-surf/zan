package installer

import (
	"bytes"
	"encoding/binary"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/tree"
)

// testPE returns a structurally valid, unsigned PE file of exactly size bytes:
// DOS header, PE signature, COFF and optional headers with 16 data
// directories, then filler that is neither zero nor aligned to anything.
func testPE(t *testing.T, size int, pe32plus bool) []byte {
	t.Helper()
	const peOff, opt = 0x80, 0x80 + 24
	if size < 512 {
		t.Fatalf("testPE needs at least 512 bytes, got %d", size)
	}
	buf := make([]byte, size)
	copy(buf, "MZ")
	binary.LittleEndian.PutUint32(buf[0x3c:], peOff)
	copy(buf[peOff:], "PE\x00\x00")
	binary.LittleEndian.PutUint16(buf[peOff+4:], 0x8664)
	magic, dirs := uint16(0x20b), 112
	if !pe32plus {
		magic, dirs = 0x10b, 96
	}
	binary.LittleEndian.PutUint16(buf[peOff+20:], uint16(dirs+16*8))
	binary.LittleEndian.PutUint16(buf[opt:], magic)
	binary.LittleEndian.PutUint32(buf[opt+dirs-4:], 16)
	for i := 512; i < size; i++ {
		buf[i] = byte(i*31 + 7)
	}
	return buf
}

func mustPEHeader(t *testing.T, buf []byte) peHeader {
	t.Helper()
	hdr, isPE, err := readPEHeader(bytes.NewReader(buf), int64(len(buf)))
	if err != nil || !isPE {
		t.Fatalf("not a PE file: isPE=%v err=%v", isPE, err)
	}
	return hdr
}

func setCertificateTable(t *testing.T, buf []byte, off, size uint32) {
	t.Helper()
	entry := mustPEHeader(t, buf).headerEnd - 8
	binary.LittleEndian.PutUint32(buf[entry:], off)
	binary.LittleEndian.PutUint32(buf[entry+4:], size)
}

func setChecksum(t *testing.T, buf []byte) {
	t.Helper()
	off := mustPEHeader(t, buf).checksumOff
	sum, err := peChecksum(bytes.NewReader(buf), int64(len(buf)), off)
	if err != nil {
		t.Fatal(err)
	}
	binary.LittleEndian.PutUint32(buf[off:], sum)
}

// signedForTest does to a PE file's layout what an Authenticode signer does:
// zero padding to an 8-byte boundary, WIN_CERTIFICATE records (each padded to
// 8 bytes), the Certificate Table entry and a fresh CheckSum. It returns the
// new file and how many padding bytes went in front of the table.
func signedForTest(t *testing.T, unsigned []byte, certLens ...int) ([]byte, int) {
	t.Helper()
	if len(certLens) == 0 {
		certLens = []int{1001}
	}
	pad := (8 - len(unsigned)%8) % 8
	out := append(bytes.Clone(unsigned), make([]byte, pad)...)
	certOff := len(out)
	for _, n := range certLens {
		rec := make([]byte, (8+n+7)&^7)
		binary.LittleEndian.PutUint32(rec, uint32(8+n)) // dwLength
		binary.LittleEndian.PutUint16(rec[4:], 0x0200)  // WIN_CERT_REVISION_2_0
		binary.LittleEndian.PutUint16(rec[6:], 0x0002)  // WIN_CERT_TYPE_PKCS_SIGNED_DATA
		for i := 0; i < n; i++ {
			rec[8+i] = 0xA5
		}
		out = append(out, rec...)
	}
	setCertificateTable(t, out, uint32(certOff), uint32(len(out)-certOff))
	setChecksum(t, out)
	return out, pad
}

func writeFile(t *testing.T, path string, data []byte) string {
	t.Helper()
	if err := os.WriteFile(path, data, 0o755); err != nil {
		t.Fatal(err)
	}
	return path
}

func readFile(t *testing.T, path string) []byte {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return data
}

var testUI = []byte("MZ-ZAN-PION-INVAR-UI-BINARY-PAYLOAD-0123456789")

// packForTest packs stub (+ testUI, + uninstaller unless nil) with a fresh
// stage of the given version into dir and returns the installer's path.
func packForTest(t *testing.T, dir string, stub, uninstaller []byte, version string) (string, Trailer) {
	t.Helper()
	stage := filepath.Join(dir, "stage-"+version)
	buildTestStage(t, stage, version)
	stubPath := writeFile(t, filepath.Join(dir, "stub.exe"), stub)
	uiPath := writeFile(t, filepath.Join(dir, "zan-setup-ui.exe"), testUI)
	uninstallerPath := ""
	if uninstaller != nil {
		uninstallerPath = writeFile(t, filepath.Join(dir, "own-uninstaller.exe"), uninstaller)
	}
	out := filepath.Join(dir, "Zan-Setup-"+version+".exe")
	tr, err := PackSFXWithUninstaller(stubPath, uiPath, uninstallerPath, stage, version, out)
	if err != nil {
		t.Fatalf("PackSFXWithUninstaller %s: %v", version, err)
	}
	return out, tr
}

// signFileForTest replaces path with its signedForTest form.
func signFileForTest(t *testing.T, path string) int {
	t.Helper()
	signed, pad := signedForTest(t, readFile(t, path))
	writeFile(t, path, signed)
	return pad
}

func wantErr(t *testing.T, err error, substr string) {
	t.Helper()
	if err == nil || !strings.Contains(err.Error(), substr) {
		t.Fatalf("want an error containing %q, got %v", substr, err)
	}
}

func wantAbsent(t *testing.T, path string) {
	t.Helper()
	if _, err := os.Lstat(path); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("%s must not exist (lstat: %v)", path, err)
	}
}

func TestPEHeaderAndChecksum(t *testing.T) {
	for _, pe32plus := range []bool{true, false} {
		buf := testPE(t, 4096, pe32plus)
		hdr := mustPEHeader(t, buf)
		if hdr.hasCertificateTable() || hdr.checksum != 0 || hdr.checksumOff != 0x80+24+64 {
			t.Fatalf("pe32plus=%v: unexpected header %+v", pe32plus, hdr)
		}
		signed, _ := signedForTest(t, buf)
		hdr = mustPEHeader(t, signed)
		if hdr.certOff != 4096 || hdr.certSize != 1016 || hdr.checksum == 0 {
			t.Fatalf("pe32plus=%v: unexpected signed header %+v", pe32plus, hdr)
		}
		if ok, err := authenticodeSigned(bytes.NewReader(signed), int64(len(signed))); !ok || err != nil {
			t.Fatalf("pe32plus=%v: authenticodeSigned = %v, %v", pe32plus, ok, err)
		}
	}

	// Not PE at all: never an error, never signed.
	for _, raw := range [][]byte{nil, []byte("MZ"), []byte("MZ-ZAN-SETUP-STUB-0123456789ABCDEF"), bytes.Repeat([]byte{0xff}, 4096)} {
		if _, isPE, err := readPEHeader(bytes.NewReader(raw), int64(len(raw))); isPE || err != nil {
			t.Fatalf("%d non-PE bytes: isPE=%v err=%v", len(raw), isPE, err)
		}
	}
	// Announces itself as PE but cannot be read as one: an error, not "unsigned".
	bad := testPE(t, 4096, true)
	binary.LittleEndian.PutUint16(bad[0x80+24:], 0x107)
	if _, _, err := readPEHeader(bytes.NewReader(bad), int64(len(bad))); err == nil {
		t.Fatal("unknown optional header magic must be an error")
	}
	if _, _, err := readPEHeader(bytes.NewReader(testPE(t, 4096, true)[:0x80+30]), 0x80+30); err == nil {
		t.Fatal("a PE cut inside its optional header must be an error")
	}
	// Fewer than five data directories: a PE that cannot carry a signature.
	short := testPE(t, 4096, true)
	binary.LittleEndian.PutUint32(short[0x80+24+108:], 4)
	binary.LittleEndian.PutUint32(short[0x80+24+112+4*8:], 4096)
	if hdr := mustPEHeader(t, short); hdr.hasCertificateTable() {
		t.Fatalf("a PE without a certificate table slot reported one: %+v", hdr)
	}

	// Reference values from a Python port of the algorithm that reproduces the
	// CheckSum the Microsoft linker stored in notepad.exe, explorer.exe (signed) and gh.exe (signed).
	kat := make([]byte, 1001)
	for i := range kat {
		kat[i] = byte(i*7 + 3)
	}
	for _, c := range []struct {
		size int64
		want uint32
	}{{1001, 0x25c5}, {1000, 0x2569}} {
		got, err := peChecksum(bytes.NewReader(kat), c.size, 64)
		if err != nil || got != c.want {
			t.Fatalf("peChecksum(%d bytes) = %#x, %v; want %#x", c.size, got, err, c.want)
		}
	}
}

// Whatever the size of the packed installer, a signer pads it to the next
// 8-byte boundary before appending the certificate table. Every one of the
// eight paddings must read back to the same installer.
func TestSignedSFXReadsBackAtEveryAlignmentPadding(t *testing.T) {
	uninstaller, _ := signedForTest(t, testPE(t, 2048, true))
	probe, probeTrailer := packForTest(t, t.TempDir(), testPE(t, 4096, true), uninstaller, "0.3.4")
	probeSize := len(readFile(t, probe))

	for wantPad := 0; wantPad < 8; wantPad++ {
		tmp := t.TempDir()
		// The stub is outside both compressed streams, so its length moves the file size byte for byte.
		grow := ((8-wantPad)%8 - probeSize%8 + 8) % 8
		// Exactly one padding uses the original probe unchanged.
		sfx, packed := probe, probeTrailer
		if grow != 0 {
			sfx, packed = packForTest(t, tmp, testPE(t, 4096+grow, true), uninstaller, "0.3.4")
		}

		unsignedTr, err := ReadTrailer(sfx)
		if err != nil || unsignedTr != packed {
			t.Fatalf("pad %d: unsigned ReadTrailer = %+v, %v", wantPad, unsignedTr, err)
		}
		if pad := signFileForTest(t, sfx); pad != wantPad {
			t.Fatalf("test setup: wanted %d padding bytes, the signer added %d", wantPad, pad)
		}
		tr, err := ReadTrailer(sfx)
		if err != nil {
			t.Fatalf("pad %d: ReadTrailer of the signed installer: %v", wantPad, err)
		}
		if tr != packed {
			t.Fatalf("pad %d: signing changed the trailer: got %+v want %+v", wantPad, tr, packed)
		}

		rep, err := VerifySFX(sfx)
		if err != nil || !rep.Signed || !rep.OwnUninstaller || rep.Trailer != packed {
			t.Fatalf("pad %d: VerifySFX = %+v, %v", wantPad, rep, err)
		}
		uiExe, uiTmp, err := ExtractEmbeddedUI(sfx, tr)
		if err != nil {
			t.Fatalf("pad %d: ExtractEmbeddedUI: %v", wantPad, err)
		}
		gotUI := readFile(t, uiExe)
		_ = os.RemoveAll(uiTmp)
		if !bytes.Equal(gotUI, testUI) {
			t.Fatalf("pad %d: embedded UI differs after signing", wantPad)
		}
		dst := filepath.Join(tmp, "extracted")
		if err := ExtractPayload(sfx, tr, dst, nil); err != nil {
			t.Fatalf("pad %d: ExtractPayload (SHA-256 verified): %v", wantPad, err)
		}
		if got := readFile(t, filepath.Join(dst, "chrome.exe")); string(got) != "fake-chromium-binary-0.3.4" {
			t.Fatalf("pad %d: extracted chrome.exe = %q", wantPad, got)
		}
		if !bytes.Equal(readFile(t, filepath.Join(dst, UninstallerName)), uninstaller) {
			t.Fatalf("pad %d: extracted %s differs from the one packed", wantPad, UninstallerName)
		}
	}
}

func TestSignedSFXWithSeveralCertificateRecords(t *testing.T) {
	uninstaller, _ := signedForTest(t, testPE(t, 2048, true))
	sfx, packed := packForTest(t, t.TempDir(), testPE(t, 4099, true), uninstaller, "0.3.4")
	signed, _ := signedForTest(t, readFile(t, sfx), 1001, 8, 3000)
	writeFile(t, sfx, signed)
	if tr, err := ReadTrailer(sfx); err != nil || tr != packed {
		t.Fatalf("ReadTrailer = %+v, %v", tr, err)
	}
}

// Everything that is not exactly "trailer, zero padding to 8 bytes, certificate
// table up to the end of the file" must be refused, never searched or guessed.
func TestReadTrailerRejectsMalformedSignedLayouts(t *testing.T) {
	tmp := t.TempDir()
	uninstaller, _ := signedForTest(t, testPE(t, 2048, true))
	probe, _ := packForTest(t, t.TempDir(), testPE(t, 4096, true), uninstaller, "0.3.4")
	grow := (5 - len(readFile(t, probe))%8 + 8) % 8 // packed size = 5 mod 8: three padding bytes
	sfx, packed := packForTest(t, tmp, testPE(t, 4096+grow, true), uninstaller, "0.3.4")
	unsigned := readFile(t, sfx)
	good, pad := signedForTest(t, unsigned)
	if pad != 3 {
		t.Fatalf("test setup: wanted 3 padding bytes, got %d", pad)
	}
	hdr := mustPEHeader(t, good)
	certOff, certSize := hdr.certOff, hdr.certSize
	put32 := func(b []byte, off uint32, v uint32) { binary.LittleEndian.PutUint32(b[off:], v) }

	cases := []struct {
		name   string
		mutate func(b []byte) []byte
		want   string // "" = os.ErrNotExist (no trailer where one is allowed)
	}{
		{"one byte after the certificate table", func(b []byte) []byte { return append(b, 0) }, "does not end at the end of the file"},
		{"garbage after the certificate table", func(b []byte) []byte { return append(b, "ZANSFX02 trailing"...) }, "does not end at the end of the file"},
		{"non-zero first padding byte", func(b []byte) []byte { b[certOff-3] = 1; return b }, "non-zero bytes between"},
		{"non-zero last padding byte", func(b []byte) []byte { b[certOff-1] = 0x80; return b }, "non-zero bytes between"},
		{"certificate table not 8-byte aligned", func(b []byte) []byte { setCertificateTable(t, b, certOff+4, certSize-4); return b }, "not 8-byte aligned"},
		{"certificate table ends before the end of the file", func(b []byte) []byte { setCertificateTable(t, b, certOff, certSize-8); return b }, "does not end at the end of the file"},
		{"certificate table ends past the end of the file", func(b []byte) []byte { setCertificateTable(t, b, certOff, certSize+8); return b }, "does not end at the end of the file"},
		{"certificate table starts early", func(b []byte) []byte { setCertificateTable(t, b, certOff-8, certSize); return b }, "does not end at the end of the file"},
		{"size without offset", func(b []byte) []byte { setCertificateTable(t, b, 0, certSize); return b }, "half-set"},
		{"offset without size", func(b []byte) []byte { setCertificateTable(t, b, certOff, 0); return b }, "half-set"},
		{"offset + size wraps 32 bits", func(b []byte) []byte { setCertificateTable(t, b, 0xfffffff8, uint32(len(b))+8); return b }, "does not end at the end of the file"},
		{"table smaller than a WIN_CERTIFICATE header", func(b []byte) []byte {
			b = b[:len(b)-4]
			setCertificateTable(t, b, uint32(len(b))-4, 4)
			return b
		}, "smaller than one WIN_CERTIFICATE header"},
		{"zero dwLength", func(b []byte) []byte { put32(b, certOff, 0); return b }, "impossible dwLength"},
		{"dwLength shorter than its own header", func(b []byte) []byte { put32(b, certOff, 7); return b }, "impossible dwLength"},
		{"dwLength past the table", func(b []byte) []byte { put32(b, certOff, certSize+1); return b }, "impossible dwLength"},
		{"dwLength leaving a garbage second record", func(b []byte) []byte { put32(b, certOff, certSize-16); return b }, "impossible dwLength"},
		// dwLength itself fits, but the 8-byte padding the record is owed runs past the table.
		{"last record without its 8-byte padding", func(b []byte) []byte {
			b = b[:len(b)-7] // the record is 8+1001 bytes, padded to 1016
			setCertificateTable(t, b, certOff, certSize-7)
			return b
		}, "impossible dwLength"},
		{"table one byte longer than its padded records", func(b []byte) []byte {
			b = append(b, 0)
			setCertificateTable(t, b, certOff, certSize+1)
			return b
		}, "stray bytes after its last record"},
		{"table eight bytes longer than its padded records", func(b []byte) []byte {
			b = append(b, make([]byte, 8)...)
			setCertificateTable(t, b, certOff, certSize+8)
			return b
		}, "impossible dwLength"},
		{"file cut inside the certificate table", func(b []byte) []byte { return b[:len(b)-16] }, "does not end at the end of the file"},
		{"file cut at the certificate table", func(b []byte) []byte { return b[:certOff] }, "does not end at the end of the file"},
		{"file cut inside the payload", func(b []byte) []byte { return b[:certOff/2] }, "does not end at the end of the file"},
		{"certificate table over the whole file", func(b []byte) []byte { setCertificateTable(t, b, 8, uint32(len(b))-8); return b }, "impossible dwLength"},
		{"one certificate record over the whole file", func(b []byte) []byte {
			setCertificateTable(t, b, 8, uint32(len(b))-8)
			put32(b, 8, uint32(len(b))-8)
			return b
		}, "leaves no room for an SFX trailer"},
		{"eight padding bytes", func(b []byte) []byte {
			b = append(b[:certOff:certOff], append(make([]byte, 8), b[certOff:]...)...)
			setCertificateTable(t, b, certOff+8, certSize)
			return b
		}, ""},
		{"trailer overwritten", func(b []byte) []byte { b[int(certOff)-pad-TrailerSize] = 'X'; return b }, ""},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			path := writeFile(t, filepath.Join(t.TempDir(), "setup.exe"), c.mutate(bytes.Clone(good)))
			_, err := ReadTrailer(path)
			switch {
			case err == nil:
				t.Fatal("ReadTrailer accepted a malformed signed installer")
			case c.want == "" && !errors.Is(err, os.ErrNotExist):
				t.Fatalf("want os.ErrNotExist, got %v", err)
			case c.want != "":
				wantErr(t, err, c.want)
			}
			if _, err := VerifySFX(path); err == nil {
				t.Fatal("VerifySFX accepted a malformed signed installer")
			}
		})
	}

	// A caller that already holds a trailer (read before the file changed) is stopped as well.
	appended := writeFile(t, filepath.Join(tmp, "appended.exe"), append(bytes.Clone(good), 0))
	instDir := filepath.Join(tmp, "Zan")
	_, err := WriteVersionedInstall(appended, packed, instDir, nil, nil)
	wantErr(t, err, "does not end at the end of the file")
	wantAbsent(t, filepath.Join(instDir, "current.json"))

	// Unsigned installers keep the strict end-of-file rule.
	if _, err := ReadTrailer(writeFile(t, filepath.Join(tmp, "padded.exe"), append(bytes.Clone(unsigned), 0))); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("an unsigned installer with a byte after its trailer: want os.ErrNotExist, got %v", err)
	}
	// Trailer fields chosen so that both sums wrap around 64 bits back to plausible values.
	wrapped := bytes.Clone(unsigned)
	trailer := wrapped[len(wrapped)-TrailerSize:]
	payloadOff := ^uint64(0) - 99
	binary.LittleEndian.PutUint64(trailer[40:], payloadOff-packed.UISize)             // UIOffset
	binary.LittleEndian.PutUint64(trailer[88:], payloadOff)                           // PayloadOffset
	binary.LittleEndian.PutUint64(trailer[96:], uint64(len(wrapped))-TrailerSize+100) // PayloadSize
	_, err = ReadTrailer(writeFile(t, filepath.Join(tmp, "wrapped.exe"), wrapped))
	wantErr(t, err, "corrupt SFX trailer offsets")
}

func TestPackSFXRefusesSignedStubAndBadUninstaller(t *testing.T) {
	tmp := t.TempDir()
	stage := filepath.Join(tmp, "stage")
	buildTestStage(t, stage, "0.3.4")
	out := filepath.Join(tmp, "out.exe")
	stub := writeFile(t, filepath.Join(tmp, "stub.exe"), testPE(t, 4096, true))
	signedStub, _ := signedForTest(t, testPE(t, 4096, true))
	signedStubPath := writeFile(t, filepath.Join(tmp, "signed-stub.exe"), signedStub)

	_, err := PackSFX(signedStubPath, "", stage, "0.3.4", out)
	wantErr(t, err, "already Authenticode-signed")

	// An uninstaller cut out of a signed file: its certificate table entry points past its end.
	dangling := writeFile(t, filepath.Join(tmp, "dangling.exe"), signedStub[:4096])
	_, err = PackSFXWithUninstaller(stub, "", dangling, stage, "0.3.4", out)
	wantErr(t, err, "does not end at the end of the file")

	_, err = PackSFXWithUninstaller(stub, "", writeFile(t, filepath.Join(tmp, "empty.exe"), nil), stage, "0.3.4", out)
	wantErr(t, err, "size out of bounds")

	writeFile(t, filepath.Join(stage, "uninstall.EXE"), signedStub)
	_, err = PackSFXWithUninstaller(stub, "", signedStubPath, stage, "0.3.4", out)
	wantErr(t, err, "refusing to add a second")
	wantAbsent(t, out)
	wantAbsent(t, out+".tmp")
}

// Unsigned installers install their stub and never touch the payload; signed
// installers install the payload's own signed Uninstall.exe or nothing. With
// the bytes that end up on disk, and the tree hash the updater will take.
func TestUninstallerSourceRule(t *testing.T) {
	stub := testPE(t, 4099, true)
	ownUnsigned := testPE(t, 2051, true)
	ownSigned, _ := signedForTest(t, ownUnsigned)

	install := func(t *testing.T, sfx string, hooks *InstallHooks) (string, error) {
		t.Helper()
		tr, err := ReadTrailer(sfx)
		if err != nil {
			t.Fatalf("ReadTrailer: %v", err)
		}
		instDir := filepath.Join(filepath.Dir(sfx), "Zan")
		_, err = WriteVersionedInstall(sfx, tr, instDir, nil, hooks)
		return instDir, err
	}
	wantUninstaller := func(t *testing.T, instDir string, want []byte, wantSigned bool) {
		t.Helper()
		path := filepath.Join(instDir, UninstallerName)
		if !bytes.Equal(readFile(t, path), want) {
			t.Fatalf("%s is not byte-identical to its source", UninstallerName)
		}
		signed, err := authenticodeSignedFile(path)
		if err != nil || signed != wantSigned {
			t.Fatalf("installed %s: signed=%v err=%v, want signed=%v and a well-formed PE", UninstallerName, signed, err, wantSigned)
		}
		if _, err := ReadTrailer(path); !errors.Is(err, os.ErrNotExist) {
			t.Fatalf("installed %s must read as a stub without payload, got %v", UninstallerName, err)
		}
		// app-<version> holds what the portable zip holds: no uninstaller.
		wantAbsent(t, filepath.Join(instDir, "app-0.3.4", UninstallerName))
		if got := readFile(t, filepath.Join(instDir, "app-0.3.4", "chrome.exe")); string(got) != "fake-chromium-binary-0.3.4" {
			t.Fatalf("app-0.3.4/chrome.exe = %q", got)
		}
	}
	// The updater takes app-<version>'s tree hash as its delta base: it has to be the hash of the tree that was packed.
	wantReleaseTree := func(t *testing.T, instDir, stage string) {
		t.Helper()
		packed, err := tree.HashDirForPlatform(stage, "win32-x64")
		if err != nil {
			t.Fatal(err)
		}
		installed, err := tree.HashInstalledDeltaBase(filepath.Join(instDir, "app-0.3.4"), "win32-x64")
		if err != nil {
			t.Fatal(err)
		}
		if installed != packed {
			t.Fatalf("app-0.3.4 hashes as %s, the tree it was packed from as %s", installed, packed)
		}
	}
	wantRefused := func(t *testing.T, instDir string, err error, substr string) {
		t.Helper()
		wantErr(t, err, substr)
		// A refused first install leaves nothing behind, not even the directory and its lock.
		wantAbsent(t, instDir)
	}

	t.Run("unsigned installer without its own uninstaller installs its stub byte for byte", func(t *testing.T) {
		sfx, _ := packForTest(t, t.TempDir(), stub, nil, "0.3.4")
		instDir, err := install(t, sfx, nil)
		if err != nil {
			t.Fatal(err)
		}
		wantUninstaller(t, instDir, stub, false)
		wantReleaseTree(t, instDir, filepath.Join(filepath.Dir(sfx), "stage-0.3.4"))
	})

	t.Run("unsigned installer whose stub has a linker CheckSum keeps it", func(t *testing.T) {
		withSum := bytes.Clone(stub)
		setChecksum(t, withSum)
		sfx, _ := packForTest(t, t.TempDir(), withSum, nil, "0.3.4")
		instDir, err := install(t, sfx, nil)
		if err != nil {
			t.Fatal(err)
		}
		wantUninstaller(t, instDir, withSum, false)
	})

	t.Run("unsigned installer whose CheckSum was rewritten after packing is refused", func(t *testing.T) {
		sfx, _ := packForTest(t, t.TempDir(), stub, nil, "0.3.4")
		rewritten := readFile(t, sfx)
		setChecksum(t, rewritten) // what a signer or `editbin /release` leaves: the sum of the whole file
		writeFile(t, sfx, rewritten)
		instDir, err := install(t, sfx, nil)
		wantRefused(t, instDir, err, "rewritten after packing")
		// The read-back after packing holds the stub to the same check, and passes the untouched installer.
		_, err = VerifySFX(sfx)
		wantErr(t, err, "rewritten after packing")
		intact, _ := packForTest(t, t.TempDir(), stub, nil, "0.3.4")
		if rep, err := VerifySFX(intact); err != nil || rep.Signed || rep.OwnUninstaller {
			t.Fatalf("VerifySFX of an untouched unsigned installer = %+v, %v", rep, err)
		}
	})

	// The payload of an unsigned installer is the application alone. A file in it called Uninstall.exe is not
	// the installer's to take, whatever it holds: it stays in app-<version>, and the stub is installed as before.
	t.Run("unsigned installer leaves a payload Uninstall.exe where it is and installs its stub", func(t *testing.T) {
		for name, payloadFile := range map[string][]byte{
			"an unsigned PE":                  ownUnsigned,
			"a signed PE":                     ownSigned,
			"a PE with a dangling cert table": ownSigned[:len(ownUnsigned)],
			"not a PE":                        []byte("the application's own uninstall helper"),
		} {
			tmp := t.TempDir()
			stage := filepath.Join(tmp, "stage")
			buildTestStage(t, stage, "0.3.4")
			writeFile(t, filepath.Join(stage, UninstallerName), payloadFile)
			sfx := filepath.Join(tmp, "setup.exe")
			if _, err := PackSFX(writeFile(t, filepath.Join(tmp, "stub.exe"), stub), "", stage, "0.3.4", sfx); err != nil {
				t.Fatalf("%s: %v", name, err)
			}
			instDir, err := install(t, sfx, nil)
			if err != nil {
				t.Fatalf("%s: %v", name, err)
			}
			if !bytes.Equal(readFile(t, filepath.Join(instDir, UninstallerName)), stub) {
				t.Fatalf("%s: the installed %s is not the installer's stub", name, UninstallerName)
			}
			if !bytes.Equal(readFile(t, filepath.Join(instDir, "app-0.3.4", UninstallerName)), payloadFile) {
				t.Fatalf("%s: the payload's %s was not left as it was in app-0.3.4", name, UninstallerName)
			}
			wantReleaseTree(t, instDir, stage)
			if rep, err := VerifySFX(sfx); err != nil || rep.Signed || rep.OwnUninstaller {
				t.Fatalf("%s: VerifySFX = %+v, %v; want the stub as the uninstaller", name, rep, err)
			}
		}

		// The same for an installer packed with an uninstaller for signing and then never signed.
		sfx, _ := packForTest(t, t.TempDir(), stub, ownSigned, "0.3.4")
		instDir, err := install(t, sfx, nil)
		if err != nil {
			t.Fatal(err)
		}
		if !bytes.Equal(readFile(t, filepath.Join(instDir, UninstallerName)), stub) ||
			!bytes.Equal(readFile(t, filepath.Join(instDir, "app-0.3.4", UninstallerName)), ownSigned) {
			t.Fatalf("an unsigned installer took the %s out of its payload", UninstallerName)
		}
	})

	t.Run("signed installer installs its own signed uninstaller untouched", func(t *testing.T) {
		sfx, _ := packForTest(t, t.TempDir(), stub, ownSigned, "0.3.4")
		signFileForTest(t, sfx)
		instDir, err := install(t, sfx, nil)
		if err != nil {
			t.Fatal(err)
		}
		wantUninstaller(t, instDir, ownSigned, true)
		// Taken out of app-<version>, which hashes as the tree that was packed (it never held the uninstaller).
		wantReleaseTree(t, instDir, filepath.Join(filepath.Dir(sfx), "stage-0.3.4"))
	})

	t.Run("signed installer without its own uninstaller is refused", func(t *testing.T) {
		sfx, tr := packForTest(t, t.TempDir(), stub, nil, "0.3.4")
		signFileForTest(t, sfx)
		// What the old code would have written: a header pointing at a table that is not there.
		cut := readFile(t, sfx)[:tr.UIOffset]
		if _, err := authenticodeSigned(bytes.NewReader(cut), int64(len(cut))); err == nil {
			t.Fatal("test setup: the stub cut out of a signed installer should have a dangling certificate table entry")
		}
		instDir, err := install(t, sfx, nil)
		wantRefused(t, instDir, err, "carries no Uninstall.exe of its own")
		_, err = VerifySFX(sfx)
		wantErr(t, err, "carries no Uninstall.exe of its own")
	})

	t.Run("signed installer with an unsigned uninstaller is refused", func(t *testing.T) {
		sfx, _ := packForTest(t, t.TempDir(), stub, ownUnsigned, "0.3.4")
		signFileForTest(t, sfx)
		instDir, err := install(t, sfx, nil)
		wantRefused(t, instDir, err, "carries an unsigned Uninstall.exe")
		_, err = VerifySFX(sfx)
		wantErr(t, err, "carries an unsigned Uninstall.exe")
	})

	t.Run("signed installer whose uninstaller has a dangling certificate table is refused", func(t *testing.T) {
		tmp := t.TempDir()
		stage := filepath.Join(tmp, "stage")
		buildTestStage(t, stage, "0.3.4")
		// Placed in the staged directory, where PackSFX does not look inside files.
		writeFile(t, filepath.Join(stage, UninstallerName), ownSigned[:len(ownUnsigned)])
		sfx := filepath.Join(tmp, "setup.exe")
		if _, err := PackSFX(writeFile(t, filepath.Join(tmp, "stub.exe"), stub), "", stage, "0.3.4", sfx); err != nil {
			t.Fatal(err)
		}
		signFileForTest(t, sfx)
		instDir, err := install(t, sfx, nil)
		wantRefused(t, instDir, err, "payload Uninstall.exe")
		_, err = VerifySFX(sfx)
		wantErr(t, err, "payload Uninstall.exe")
	})

	t.Run("a refused or failed upgrade leaves the previous uninstaller in place", func(t *testing.T) {
		tmp := t.TempDir()
		v4dir, v5dir, v5bad := filepath.Join(tmp, "v4"), filepath.Join(tmp, "v5"), filepath.Join(tmp, "v5bad")
		for _, d := range []string{v4dir, v5dir, v5bad} {
			if err := os.MkdirAll(d, 0o755); err != nil {
				t.Fatal(err)
			}
		}
		sfx4, tr4 := packForTest(t, v4dir, stub, ownSigned, "0.3.4")
		signFileForTest(t, sfx4)
		instDir := filepath.Join(tmp, "Zan")
		if _, err := WriteVersionedInstall(sfx4, tr4, instDir, nil, nil); err != nil {
			t.Fatal(err)
		}
		wantUninstaller(t, instDir, ownSigned, true)

		// 0.3.5 signed without an uninstaller of its own: refused before anything live is touched.
		bad5, trBad5 := packForTest(t, v5bad, stub, nil, "0.3.5")
		signFileForTest(t, bad5)
		_, err := WriteVersionedInstall(bad5, trBad5, instDir, nil, nil)
		wantErr(t, err, "carries no Uninstall.exe of its own")
		wantUninstaller(t, instDir, ownSigned, true)
		wantAbsent(t, filepath.Join(instDir, "app-0.3.5"))

		// 0.3.5 with another uninstaller, failing after it was put in place: rolled back.
		newer, _ := signedForTest(t, testPE(t, 3001, true))
		sfx5, tr5 := packForTest(t, v5dir, stub, newer, "0.3.5")
		signFileForTest(t, sfx5)
		_, err = WriteVersionedInstall(sfx5, tr5, instDir, nil, &InstallHooks{
			PostActivate: func(_, _ string) error { return errors.New("simulated registry write failure") },
		})
		wantErr(t, err, "simulated registry write failure")
		wantUninstaller(t, instDir, ownSigned, true)
		wantAbsent(t, filepath.Join(instDir, "app-0.3.5"))

		if _, err := WriteVersionedInstall(sfx5, tr5, instDir, nil, nil); err != nil {
			t.Fatal(err)
		}
		if !bytes.Equal(readFile(t, filepath.Join(instDir, UninstallerName)), newer) {
			t.Fatal("the upgrade did not replace Uninstall.exe with the new installer's own")
		}
		wantAbsent(t, filepath.Join(instDir, "app-0.3.5", UninstallerName))
		wantAbsent(t, filepath.Join(instDir, UninstallerName+".zan-bak"))
	})
}

func TestVerifySFXCatchesTamperingAfterSigning(t *testing.T) {
	tmp := t.TempDir()
	own, _ := signedForTest(t, testPE(t, 2048, true))
	sfx, tr := packForTest(t, tmp, testPE(t, 4096, true), own, "0.3.4")
	signFileForTest(t, sfx)
	good := readFile(t, sfx)

	ui := bytes.Clone(good)
	ui[tr.UIOffset+2] ^= 0xff
	_, err := VerifySFX(writeFile(t, filepath.Join(tmp, "ui.exe"), ui))
	wantErr(t, err, "embedded UI SHA-256 mismatch")

	payload := bytes.Clone(good)
	payload[tr.PayloadOffset+tr.PayloadSize-1] ^= 0xff
	if _, err := VerifySFX(writeFile(t, filepath.Join(tmp, "payload.exe"), payload)); err == nil {
		t.Fatal("VerifySFX accepted a tampered payload")
	}
}

// The same round trip with the real zan-setup.exe as the Go linker writes it.
func TestRealSetupStubSignedRoundTrip(t *testing.T) {
	if testing.Short() {
		t.Skip("builds cmd/zan-setup for windows/amd64")
	}
	goBin, err := exec.LookPath("go")
	if err != nil {
		t.Skip("no go toolchain on PATH to build cmd/zan-setup")
	}
	tmp := t.TempDir()
	stubPath := filepath.Join(tmp, "zan-setup.exe")
	build := exec.Command(goBin, "build", "-trimpath", "-ldflags", "-H=windowsgui -s -w", "-o", stubPath, "github.com/AFK-surf/zan/updater/cmd/zan-setup")
	build.Env = append(os.Environ(), "GOOS=windows", "GOARCH=amd64", "CGO_ENABLED=0", "GOFLAGS=")
	if out, err := build.CombinedOutput(); err != nil {
		t.Fatalf("go build cmd/zan-setup: %v\n%s", err, out)
	}
	stub := readFile(t, stubPath)
	hdr := mustPEHeader(t, stub)
	if hdr.hasCertificateTable() {
		t.Fatalf("freshly linked stub claims a certificate table: %+v", hdr)
	}
	t.Logf("zan-setup.exe: %d bytes, linker CheckSum %#x", len(stub), hdr.checksum)

	// Development build: unsigned, no uninstaller of its own, stub cut out byte for byte.
	devDir := filepath.Join(tmp, "dev")
	if err := os.MkdirAll(devDir, 0o755); err != nil {
		t.Fatal(err)
	}
	dev, devTr := packForTest(t, devDir, stub, nil, "0.3.4")
	devInst := filepath.Join(devDir, "Zan")
	if _, err := WriteVersionedInstall(dev, devTr, devInst, nil, nil); err != nil {
		t.Fatalf("unsigned install: %v", err)
	}
	if !bytes.Equal(readFile(t, filepath.Join(devInst, UninstallerName)), stub) {
		t.Fatal("unsigned install: Uninstall.exe is not the stub byte for byte")
	}

	// Release build: the stub signed on its own as Uninstall.exe, then the packed installer signed.
	relDir := filepath.Join(tmp, "release")
	if err := os.MkdirAll(relDir, 0o755); err != nil {
		t.Fatal(err)
	}
	uninstaller, _ := signedForTest(t, stub)
	sfx, packed := packForTest(t, relDir, stub, uninstaller, "0.3.4")
	pad := signFileForTest(t, sfx)
	tr, err := ReadTrailer(sfx)
	if err != nil || tr != packed {
		t.Fatalf("signed installer (%d padding bytes): ReadTrailer = %+v, %v", pad, tr, err)
	}
	if rep, err := VerifySFX(sfx); err != nil || !rep.Signed || !rep.OwnUninstaller {
		t.Fatalf("VerifySFX = %+v, %v", rep, err)
	}
	uiExe, uiTmp, err := ExtractEmbeddedUI(sfx, tr)
	if err != nil {
		t.Fatalf("ExtractEmbeddedUI: %v", err)
	}
	defer os.RemoveAll(uiTmp)
	if !bytes.Equal(readFile(t, uiExe), testUI) {
		t.Fatal("embedded UI differs after signing")
	}
	instDir := filepath.Join(relDir, "Zan")
	if _, err := WriteVersionedInstall(sfx, tr, instDir, nil, nil); err != nil {
		t.Fatalf("signed install: %v", err)
	}
	installed := filepath.Join(instDir, UninstallerName)
	if !bytes.Equal(readFile(t, installed), uninstaller) {
		t.Fatal("signed install: Uninstall.exe is not the separately signed file")
	}
	if signed, err := authenticodeSignedFile(installed); !signed || err != nil {
		t.Fatalf("signed install: Uninstall.exe signed=%v err=%v", signed, err)
	}
	if _, err := ReadTrailer(installed); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("a signed Uninstall.exe must read as a stub without payload, got %v", err)
	}
}
