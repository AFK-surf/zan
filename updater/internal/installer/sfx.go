package installer

import (
	"archive/tar"
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"strings"

	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/klauspost/compress/zstd"
)

const (
	TrailerSize  = 144
	TrailerMagic = "ZANSFX02"
	MarkerFile   = ".zan-installed"
	// UninstallerName is the uninstaller in the install root and, when the
	// installer ships one of its own, at the root of the payload.
	UninstallerName = "Uninstall.exe"

	maxEmbeddedUIBytes  = 64 << 20 // 64 MiB hard cap for embedded native UI binary
	maxUninstallerBytes = 64 << 20 // 64 MiB hard cap for a payload Uninstall.exe
	maxPayloadBytes     = 2 << 30  // 2 GiB hard cap for uncompressed payload
)

// SyncExtractedFile flushes each payload file ExtractPayload writes; tests replace it.
var SyncExtractedFile = func(f *os.File) error { return f.Sync() }

// ErrInstallCancelled is returned when extraction is cancelled gracefully before activation.
var ErrInstallCancelled = errors.New("installation cancelled")

// Trailer describes a single-file ZANSFX02 self-extracting installer layout:
//
//	[Go stub EXE (0..UIOffset)]
//	[zstd(zan-setup-ui.exe) (UIOffset..PayloadOffset), optional when UISize == 0]
//	[solid tar.zst(Zan payload) (PayloadOffset..PayloadOffset+PayloadSize)]
//	[144-byte ZANSFX02 trailer]
//	[only once Authenticode-signed: 0..7 zero bytes up to an 8-byte boundary, PE certificate table]
type Trailer struct {
	Version          string
	UIOffset         uint64
	UISize           uint64
	UISHA256         [32]byte
	PayloadOffset    uint64
	PayloadSize      uint64
	UncompressedSize uint64
	PayloadSHA256    [32]byte
}

type ProgressFunc func(stage string, percent int)

type CurrentPointer struct {
	Version string `json:"version"`
	AppDir  string `json:"appDir"`
}

// InstallManifest is persisted atomically to `.zan-installed` so uninstall and
// upgrades operate strictly on exact Zan-owned paths.
type InstallManifest struct {
	Format           string   `json:"format"`
	Version          string   `json:"version"`
	AppDir           string   `json:"appDir"`
	OwnedAppDirs     []string `json:"ownedAppDirs"`
	OwnedStagingDirs []string `json:"ownedStagingDirs,omitempty"`
	OwnedRootFiles   []string `json:"ownedRootFiles"`
	DesktopShortcut  bool     `json:"desktopShortcut"`
}

// InstallHooks allows platform-specific integration steps (AppContainer ACL,
// shortcuts, HKCU registry) to participate in transactional rollback.
type InstallHooks struct {
	// PreActivate runs on the verified staging directory BEFORE it is swapped
	// into app-<version> (e.g. granting Windows AppContainer RX ACL).
	PreActivate func(stageDir string) error
	// PostActivate runs AFTER files, current.json, and .zan-installed are
	// written, while the previous version backup is still retained for rollback.
	PostActivate func(instDir, appDir string) error
	// DesktopShortcut records whether a Desktop shortcut was requested.
	DesktopShortcut bool
	// LockPath overrides the lock file path (defaults to instDir/.install.lock).
	LockPath string
	// CancelCh allows graceful cancellation during staging extraction (ignored once atomic activation begins).
	CancelCh <-chan struct{}
}

var windowsReservedNames = map[string]bool{
	"CON": true, "PRN": true, "AUX": true, "NUL": true,
	"COM1": true, "COM2": true, "COM3": true, "COM4": true,
	"COM5": true, "COM6": true, "COM7": true, "COM8": true, "COM9": true,
	"LPT1": true, "LPT2": true, "LPT3": true, "LPT4": true,
	"LPT5": true, "LPT6": true, "LPT7": true, "LPT8": true, "LPT9": true,
}

// ValidateVersion enforces that version is a safe single path component
// (`^[0-9A-Za-z][0-9A-Za-z._-]{0,31}$`) free of traversal, separators, or
// Windows reserved device names.
func ValidateVersion(version string) error {
	if len(version) == 0 || len(version) > 32 {
		return fmt.Errorf("invalid version %q (1..32 ASCII bytes required)", version)
	}
	if strings.Contains(version, "..") {
		return fmt.Errorf("invalid version %q: contains '..'", version)
	}
	if strings.HasSuffix(version, ".") || strings.HasSuffix(version, " ") {
		return fmt.Errorf("invalid version %q: trailing dot or space", version)
	}
	for i := 0; i < len(version); i++ {
		c := version[i]
		isAlphaNum := (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
		if i == 0 && !isAlphaNum {
			return fmt.Errorf("invalid version %q: must start with ASCII alphanumeric", version)
		}
		if !isAlphaNum && c != '.' && c != '-' && c != '_' {
			return fmt.Errorf("invalid version %q: illegal byte %q", version, c)
		}
	}
	base := strings.ToUpper(strings.SplitN(version, ".", 2)[0])
	if windowsReservedNames[base] {
		return fmt.Errorf("invalid version %q: reserved Windows name", version)
	}
	return nil
}

func validateArchivePathComponent(comp string) error {
	if comp == "" || comp == "." || comp == ".." {
		return fmt.Errorf("unsafe path component %q", comp)
	}
	if strings.HasSuffix(comp, ".") || strings.HasSuffix(comp, " ") {
		return fmt.Errorf("Windows-invalid trailing dot/space in %q", comp)
	}
	for i := 0; i < len(comp); i++ {
		c := comp[i]
		if c < 0x20 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || c == '\\' || c == '/' {
			return fmt.Errorf("Windows-invalid character in %q", comp)
		}
	}
	base := strings.ToUpper(strings.SplitN(comp, ".", 2)[0])
	if windowsReservedNames[base] {
		return fmt.Errorf("Windows reserved device name %q", comp)
	}
	return nil
}

// PackSFX builds a self-extracting ZANSFX02 installer binary from stubPath,
// optional embedded native UI binary uiPath (pass "" for stub+payload only),
// and a solid zstd-compressed tar archive of srcDir.
func PackSFX(stubPath, uiPath, srcDir, version, outPath string) (Trailer, error) {
	return PackSFXWithUninstaller(stubPath, uiPath, "", srcDir, version, outPath)
}

// PackSFXWithUninstaller is PackSFX with uninstallerPath (unless "") added to
// the payload as its root Uninstall.exe, for an installer that is then
// Authenticode-signed: once signed, WriteVersionedInstall installs that file
// as it is instead of cutting the stub out of the running installer, whose
// stub is no longer a complete file on its own. The stub itself must be
// unsigned; the packed installer is what gets signed. Left unsigned, the
// installer treats the file as any other payload file.
func PackSFXWithUninstaller(stubPath, uiPath, uninstallerPath, srcDir, version, outPath string) (Trailer, error) {
	var zero Trailer
	if err := ValidateVersion(version); err != nil {
		return zero, err
	}
	stubBytes, err := os.ReadFile(stubPath)
	if err != nil {
		return zero, fmt.Errorf("read stub %s: %w", stubPath, err)
	}
	if len(stubBytes) == 0 {
		return zero, errors.New("empty installer stub")
	}
	if hdr, isPE, err := readPEHeader(bytes.NewReader(stubBytes), int64(len(stubBytes))); err != nil {
		return zero, fmt.Errorf("installer stub %s: %w", stubPath, err)
	} else if isPE && hdr.hasCertificateTable() {
		return zero, fmt.Errorf("installer stub %s is already Authenticode-signed: pack the unsigned stub and sign the packed installer", stubPath)
	}
	var uninstBytes []byte
	if uninstallerPath != "" {
		if uninstBytes, err = os.ReadFile(uninstallerPath); err != nil {
			return zero, fmt.Errorf("read uninstaller %s: %w", uninstallerPath, err)
		}
		if len(uninstBytes) == 0 || uint64(len(uninstBytes)) > maxUninstallerBytes {
			return zero, fmt.Errorf("uninstaller %s size out of bounds: %d", uninstallerPath, len(uninstBytes))
		}
		if _, err := authenticodeSigned(bytes.NewReader(uninstBytes), int64(len(uninstBytes))); err != nil {
			return zero, fmt.Errorf("uninstaller %s: %w", uninstallerPath, err)
		}
	}

	if err := os.MkdirAll(filepath.Dir(outPath), 0o755); err != nil {
		return zero, err
	}
	tmpOut := outPath + ".tmp"
	f, err := os.Create(tmpOut)
	if err != nil {
		return zero, err
	}
	cleanupTmp := true
	defer func() {
		if cleanupTmp {
			_ = f.Close()
			_ = os.Remove(tmpOut)
		}
	}()

	if _, err := f.Write(stubBytes); err != nil {
		return zero, err
	}
	uiOffset := uint64(len(stubBytes))

	var uiSize uint64
	var uiSum [32]byte
	if uiPath != "" {
		uiRaw, err := os.ReadFile(uiPath)
		if err != nil {
			return zero, fmt.Errorf("read embedded UI %s: %w", uiPath, err)
		}
		if len(uiRaw) == 0 {
			return zero, errors.New("empty embedded UI binary")
		}
		if uint64(len(uiRaw)) > maxEmbeddedUIBytes {
			return zero, fmt.Errorf("embedded UI binary exceeds %d bytes", maxEmbeddedUIBytes)
		}
		uiHasher := sha256.New()
		uiCW := &countingWriter{w: io.MultiWriter(f, uiHasher)}
		uiZW, err := zstd.NewWriter(uiCW, zstd.WithEncoderLevel(zstd.SpeedBestCompression))
		if err != nil {
			return zero, err
		}
		if _, err := uiZW.Write(uiRaw); err != nil {
			_ = uiZW.Close()
			return zero, err
		}
		if err := uiZW.Close(); err != nil {
			return zero, err
		}
		uiSize = uiCW.n
		copy(uiSum[:], uiHasher.Sum(nil))
	}

	payloadOffset := uiOffset + uiSize
	hasher := sha256.New()
	cw := &countingWriter{w: io.MultiWriter(f, hasher)}
	zw, err := zstd.NewWriter(cw,
		zstd.WithEncoderLevel(zstd.SpeedBestCompression),
		zstd.WithWindowSize(32<<20),
	)
	if err != nil {
		return zero, err
	}
	tw := tar.NewWriter(zw)

	var uncompressedTotal uint64
	seenLower := map[string]string{}
	err = filepath.Walk(srcDir, func(p string, info os.FileInfo, walkErr error) error {
		if walkErr != nil {
			return walkErr
		}
		rel, err := filepath.Rel(srcDir, p)
		if err != nil {
			return err
		}
		if rel == "." {
			return nil
		}
		slashRel := filepath.ToSlash(rel)
		for _, comp := range strings.Split(slashRel, "/") {
			if err := validateArchivePathComponent(comp); err != nil {
				return fmt.Errorf("pack %q: %w", slashRel, err)
			}
		}
		lowerKey := strings.ToLower(slashRel)
		if prev, dup := seenLower[lowerKey]; dup {
			return fmt.Errorf("case-colliding archive paths: %q and %q", prev, slashRel)
		}
		seenLower[lowerKey] = slashRel

		if info.Mode()&os.ModeSymlink != 0 {
			return fmt.Errorf("refusing to pack symlink %q", slashRel)
		}
		if info.IsDir() {
			hdr := &tar.Header{
				Name:     slashRel + "/",
				Mode:     0o755,
				Typeflag: tar.TypeDir,
			}
			return tw.WriteHeader(hdr)
		}
		if !info.Mode().IsRegular() {
			return nil
		}
		hdr := &tar.Header{
			Name:     slashRel,
			Mode:     int64(info.Mode().Perm()),
			Size:     info.Size(),
			Typeflag: tar.TypeReg,
		}
		if err := tw.WriteHeader(hdr); err != nil {
			return err
		}
		in, err := os.Open(p)
		if err != nil {
			return err
		}
		n, copyErr := io.Copy(tw, in)
		closeErr := in.Close()
		if copyErr != nil {
			return copyErr
		}
		if closeErr != nil {
			return closeErr
		}
		uncompressedTotal += uint64(n)
		if uncompressedTotal > maxPayloadBytes {
			return fmt.Errorf("payload uncompressed size exceeds limit %d", maxPayloadBytes)
		}
		return nil
	})
	if err == nil && uninstBytes != nil {
		prev, dup := seenLower[strings.ToLower(UninstallerName)]
		uncompressedTotal += uint64(len(uninstBytes))
		switch {
		case dup:
			err = fmt.Errorf("payload already carries %q; refusing to add a second %s", prev, UninstallerName)
		case uncompressedTotal > maxPayloadBytes:
			err = fmt.Errorf("payload uncompressed size exceeds limit %d", maxPayloadBytes)
		default:
			hdr := &tar.Header{Name: UninstallerName, Mode: 0o755, Size: int64(len(uninstBytes)), Typeflag: tar.TypeReg}
			if err = tw.WriteHeader(hdr); err == nil {
				_, err = tw.Write(uninstBytes)
			}
		}
	}
	if err != nil {
		_ = tw.Close()
		_ = zw.Close()
		return zero, err
	}
	if err := tw.Close(); err != nil {
		_ = zw.Close()
		return zero, err
	}
	if err := zw.Close(); err != nil {
		return zero, err
	}

	var sum [32]byte
	copy(sum[:], hasher.Sum(nil))
	tr := Trailer{
		Version:          version,
		UIOffset:         uiOffset,
		UISize:           uiSize,
		UISHA256:         uiSum,
		PayloadOffset:    payloadOffset,
		PayloadSize:      cw.n,
		UncompressedSize: uncompressedTotal,
		PayloadSHA256:    sum,
	}
	if _, err := f.Write(encodeTrailer(tr)); err != nil {
		return zero, err
	}
	if err := f.Close(); err != nil {
		return zero, err
	}
	if err := os.Rename(tmpOut, outPath); err != nil {
		return zero, err
	}
	cleanupTmp = false
	return tr, nil
}

func encodeTrailer(tr Trailer) []byte {
	buf := make([]byte, TrailerSize)
	copy(buf[0:8], TrailerMagic)
	copy(buf[8:40], tr.Version)
	binary.LittleEndian.PutUint64(buf[40:48], tr.UIOffset)
	binary.LittleEndian.PutUint64(buf[48:56], tr.UISize)
	copy(buf[56:88], tr.UISHA256[:])
	binary.LittleEndian.PutUint64(buf[88:96], tr.PayloadOffset)
	binary.LittleEndian.PutUint64(buf[96:104], tr.PayloadSize)
	binary.LittleEndian.PutUint64(buf[104:112], tr.UncompressedSize)
	copy(buf[112:144], tr.PayloadSHA256[:])
	return buf
}

// trailerEnd returns the offset just past the ZANSFX02 trailer of an installer
// of the given size: the end of the file, or, once the installer is
// Authenticode-signed, the start of what the signer appended. A signer pads
// the file with zeros to an 8-byte boundary (0..7 bytes), appends the
// certificate table and records it in the PE header, so the trailer is looked
// for only at those eight places, and only in front of padding that is all
// zeros and a table that ends the file. Returns os.ErrNotExist when a signed
// file has no trailer there (a signed stub, such as an installed Uninstall.exe).
func trailerEnd(f io.ReaderAt, size int64) (int64, error) {
	hdr, isPE, err := readPEHeader(f, size)
	if err != nil {
		return 0, err
	}
	if !isPE || !hdr.hasCertificateTable() {
		return size, nil
	}
	if err := validateCertificateTable(f, size, hdr); err != nil {
		return 0, err
	}
	const maxPad = 7
	certOff := int64(hdr.certOff)
	if certOff < TrailerSize {
		return 0, fmt.Errorf("PE certificate table at offset %d leaves no room for an SFX trailer", certOff)
	}
	tail := make([]byte, min(certOff, TrailerSize+maxPad))
	if _, err := f.ReadAt(tail, certOff-int64(len(tail))); err != nil {
		return 0, err
	}
	for pad := 0; pad <= maxPad && pad+TrailerSize <= len(tail); pad++ {
		end := len(tail) - pad
		if string(tail[end-TrailerSize:end-TrailerSize+len(TrailerMagic)]) != TrailerMagic {
			continue
		}
		if !bytes.Equal(tail[end:], make([]byte, pad)) {
			return 0, errors.New("non-zero bytes between the SFX trailer and the PE certificate table")
		}
		return certOff - int64(pad), nil
	}
	return 0, os.ErrNotExist
}

// ReadTrailer reads the 144-byte trailer of exePath: the last bytes of the
// file, or the last bytes in front of its Authenticode signature (see
// trailerEnd). Returns os.ErrNotExist if the binary is an unbundled stub
// (e.g. installed Uninstall.exe).
func ReadTrailer(exePath string) (Trailer, error) {
	var tr Trailer
	f, err := os.Open(exePath)
	if err != nil {
		return tr, err
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil {
		return tr, err
	}
	if st.Size() < TrailerSize {
		return tr, os.ErrNotExist
	}
	end, err := trailerEnd(f, st.Size())
	if err != nil {
		return tr, err
	}
	buf := make([]byte, TrailerSize)
	if _, err := f.ReadAt(buf, end-TrailerSize); err != nil {
		return tr, err
	}
	if string(buf[0:8]) != TrailerMagic {
		return tr, os.ErrNotExist
	}
	tr.Version = strings.TrimRight(string(buf[8:40]), "\x00")
	tr.UIOffset = binary.LittleEndian.Uint64(buf[40:48])
	tr.UISize = binary.LittleEndian.Uint64(buf[48:56])
	copy(tr.UISHA256[:], buf[56:88])
	tr.PayloadOffset = binary.LittleEndian.Uint64(buf[88:96])
	tr.PayloadSize = binary.LittleEndian.Uint64(buf[96:104])
	tr.UncompressedSize = binary.LittleEndian.Uint64(buf[104:112])
	copy(tr.PayloadSHA256[:], buf[112:144])

	if err := ValidateVersion(tr.Version); err != nil {
		return tr, fmt.Errorf("corrupt SFX trailer version: %w", err)
	}
	if tr.UIOffset == 0 || tr.PayloadOffset == 0 || tr.PayloadSize == 0 {
		return tr, errors.New("corrupt SFX trailer offsets")
	}
	// No field may exceed the file, so none of the sums below can wrap around.
	if limit := uint64(end); tr.UIOffset > limit || tr.UISize > limit || tr.PayloadOffset > limit || tr.PayloadSize > limit {
		return tr, errors.New("corrupt SFX trailer offsets")
	}
	if tr.UIOffset+tr.UISize != tr.PayloadOffset {
		return tr, errors.New("corrupt SFX UI/payload boundary")
	}
	if tr.PayloadOffset+tr.PayloadSize+TrailerSize != uint64(end) {
		return tr, fmt.Errorf("SFX payload bounds mismatch: offset=%d size=%d trailer end=%d file=%d",
			tr.PayloadOffset, tr.PayloadSize, end, st.Size())
	}
	if tr.UncompressedSize == 0 || tr.UncompressedSize > maxPayloadBytes {
		return tr, fmt.Errorf("SFX uncompressed size out of range: %d", tr.UncompressedSize)
	}
	return tr, nil
}

// ExtractEmbeddedUI verifies the embedded native GPU UI binary's SHA-256 and
// extracts it into a private per-run temporary directory.
func ExtractEmbeddedUI(exePath string, tr Trailer) (uiExePath, tempDir string, err error) {
	if tr.UISize == 0 {
		return "", "", errors.New("installer binary has no embedded UI payload")
	}
	f, err := os.Open(exePath)
	if err != nil {
		return "", "", err
	}
	defer f.Close()

	hasher := sha256.New()
	sr := io.NewSectionReader(f, int64(tr.UIOffset), int64(tr.UISize))
	tee := io.TeeReader(sr, hasher)
	zr, err := zstd.NewReader(tee)
	if err != nil {
		return "", "", fmt.Errorf("open embedded UI stream: %w", err)
	}
	defer zr.Close()

	limited := io.LimitReader(zr, maxEmbeddedUIBytes+1)
	rawUI, err := io.ReadAll(limited)
	if err != nil {
		return "", "", fmt.Errorf("decompress embedded UI: %w", err)
	}
	if uint64(len(rawUI)) > maxEmbeddedUIBytes || len(rawUI) == 0 {
		return "", "", fmt.Errorf("embedded UI size out of bounds: %d", len(rawUI))
	}
	if _, err := io.Copy(io.Discard, tee); err != nil {
		return "", "", err
	}
	var got [32]byte
	copy(got[:], hasher.Sum(nil))
	if !bytes.Equal(got[:], tr.UISHA256[:]) {
		return "", "", fmt.Errorf("embedded UI SHA-256 mismatch: expected %x, got %x", tr.UISHA256, got)
	}

	tmpDir, err := os.MkdirTemp("", "zan-setup-ui-*")
	if err != nil {
		return "", "", err
	}
	name := "zan-setup-ui"
	if runtime.GOOS == "windows" {
		name = "zan-setup-ui.exe"
	}
	outPath := filepath.Join(tmpDir, name)
	outFile, err := os.OpenFile(outPath, os.O_CREATE|os.O_WRONLY|os.O_EXCL, 0o700)
	if err != nil {
		_ = os.RemoveAll(tmpDir)
		return "", "", err
	}
	if _, err := outFile.Write(rawUI); err != nil {
		_ = outFile.Close()
		_ = os.RemoveAll(tmpDir)
		return "", "", err
	}
	if err := outFile.Close(); err != nil {
		_ = os.RemoveAll(tmpDir)
		return "", "", err
	}
	return outPath, tmpDir, nil
}

func rejectSymlink(path string) error {
	fi, err := os.Lstat(path)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return err
	}
	if fi.Mode()&os.ModeSymlink != 0 {
		return fmt.Errorf("refusing symlink/reparse point at %s", path)
	}
	return nil
}

// ReadMarker parses `.zan-installed` (both ZANSFX02 JSON manifest and legacy
// `zan=...` plain-text markers). Symlinks are rejected.
func ReadMarker(instDir string) (InstallManifest, bool, error) {
	var zero InstallManifest
	markerPath := filepath.Join(instDir, MarkerFile)
	fi, err := os.Lstat(markerPath)
	if errors.Is(err, os.ErrNotExist) {
		return zero, false, nil
	}
	if err != nil {
		return zero, false, err
	}
	if fi.Mode()&os.ModeSymlink != 0 || !fi.Mode().IsRegular() {
		return zero, false, fmt.Errorf("invalid ownership marker %s (not a regular file)", markerPath)
	}
	raw, err := os.ReadFile(markerPath)
	if err != nil {
		return zero, false, err
	}
	trimmed := bytes.TrimSpace(raw)
	if len(trimmed) > 0 && trimmed[0] == '{' {
		var m InstallManifest
		if err := json.Unmarshal(trimmed, &m); err != nil {
			return zero, false, fmt.Errorf("corrupt %s manifest: %w", MarkerFile, err)
		}
		if m.Format != "zan-manifest-v1" || ValidateVersion(m.Version) != nil {
			return zero, false, fmt.Errorf("invalid %s manifest metadata", MarkerFile)
		}
		return m, true, nil
	}
	// Accept legacy plain-text `zan=<ver>` markers from older installs.
	if strings.HasPrefix(string(trimmed), "zan=") {
		lines := strings.Split(strings.ReplaceAll(string(trimmed), "\r\n", "\n"), "\n")
		ver := strings.TrimPrefix(lines[0], "zan=")
		return InstallManifest{
			Format:  "legacy-text",
			Version: strings.TrimSpace(ver),
		}, true, nil
	}
	return zero, false, fmt.Errorf("unrecognized %s marker format", MarkerFile)
}

// VerifyOwnedInstall confirms instDir is a genuine Zan-owned directory (not a
// symlink and carrying a valid regular `.zan-installed` marker).
func VerifyOwnedInstall(instDir string) (InstallManifest, error) {
	if err := rejectSymlink(instDir); err != nil {
		return InstallManifest{}, err
	}
	m, exists, err := ReadMarker(instDir)
	if err != nil {
		return InstallManifest{}, err
	}
	if !exists {
		return InstallManifest{}, fmt.Errorf("refusing operation on %s: missing %s marker", instDir, MarkerFile)
	}
	return m, nil
}

// ValidateInstallDir refuses installing into a symlink or a non-empty directory
// that does not already contain a valid Zan ownership marker.
func ValidateInstallDir(instDir string) error {
	if err := rejectSymlink(instDir); err != nil {
		return err
	}
	_, exists, err := ReadMarker(instDir)
	if err != nil {
		return err
	}
	if exists {
		return nil
	}
	entries, err := os.ReadDir(instDir)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return err
	}
	if len(entries) > 0 {
		for _, e := range entries {
			if e.Name() == ".install.lock" {
				continue
			}
			return fmt.Errorf("target directory %s is not empty and is not an existing Zan installation", instDir)
		}
	}
	return nil
}

// ExtractPayload verifies the SHA-256 of the embedded payload while streaming
// its tar.zst contents into a fresh staging directory with strict Windows path,
// symlink/reparse-point, duplicate-alias, and size-bound protection.
func ExtractPayload(exePath string, tr Trailer, dstDir string, onProgress ProgressFunc) error {
	return extractPayloadWithCancel(exePath, tr, dstDir, onProgress, nil)
}

// ExtractPayloadWithCancel is ExtractPayload that stops with ErrInstallCancelled once cancelCh is closed.
func ExtractPayloadWithCancel(exePath string, tr Trailer, dstDir string, onProgress ProgressFunc, cancelCh <-chan struct{}) error {
	return extractPayloadWithCancel(exePath, tr, dstDir, onProgress, cancelCh)
}

func extractPayloadWithCancel(exePath string, tr Trailer, dstDir string, onProgress ProgressFunc, cancelCh <-chan struct{}) error {
	checkCancel := func() error {
		if cancelCh == nil {
			return nil
		}
		select {
		case <-cancelCh:
			return ErrInstallCancelled
		default:
			return nil
		}
	}
	if err := checkCancel(); err != nil {
		return err
	}
	f, err := os.Open(exePath)
	if err != nil {
		return err
	}
	defer f.Close()

	if err := rejectSymlink(dstDir); err != nil {
		return err
	}
	if err := os.MkdirAll(dstDir, 0o755); err != nil {
		return err
	}
	absDst, err := filepath.Abs(dstDir)
	if err != nil {
		return err
	}

	hasher := sha256.New()
	sr := io.NewSectionReader(f, int64(tr.PayloadOffset), int64(tr.PayloadSize))
	tee := io.TeeReader(sr, hasher)

	zr, err := zstd.NewReader(tee)
	if err != nil {
		return err
	}
	defer zr.Close()

	trReader := tar.NewReader(zr)
	var written uint64
	seenLower := map[string]string{}
	lastPct := -1
	emit := func(pct int) {
		if onProgress != nil && pct != lastPct {
			lastPct = pct
			onProgress("extracting", pct)
		}
	}
	emit(0)

	for {
		if err := checkCancel(); err != nil {
			return err
		}
		hdr, err := trReader.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return fmt.Errorf("read payload tar: %w", err)
		}
		rawName := strings.TrimSuffix(hdr.Name, "/")
		if rawName == "" || rawName == "." {
			continue
		}
		if strings.HasPrefix(rawName, "/") || strings.HasPrefix(rawName, "\\") {
			return fmt.Errorf("unsafe absolute archive entry: %q", hdr.Name)
		}
		parts := strings.Split(strings.ReplaceAll(rawName, "\\", "/"), "/")
		for _, comp := range parts {
			if err := validateArchivePathComponent(comp); err != nil {
				return fmt.Errorf("unsafe archive entry %q: %w", hdr.Name, err)
			}
		}
		clean := filepath.Clean(filepath.Join(parts...))
		target := filepath.Join(absDst, clean)
		relCheck, err := filepath.Rel(absDst, target)
		if err != nil || relCheck == ".." || strings.HasPrefix(relCheck, ".."+string(os.PathSeparator)) || filepath.IsAbs(relCheck) {
			return fmt.Errorf("archive entry escapes destination: %q", hdr.Name)
		}

		lowerKey := strings.ToLower(filepath.ToSlash(clean))
		if prev, dup := seenLower[lowerKey]; dup {
			return fmt.Errorf("duplicate/alias archive entry %q collides with %q", hdr.Name, prev)
		}
		seenLower[lowerKey] = hdr.Name

		switch hdr.Typeflag {
		case tar.TypeDir:
			if err := os.MkdirAll(target, 0o755); err != nil {
				return err
			}
			if err := rejectSymlink(target); err != nil {
				return err
			}
		case tar.TypeReg, tar.TypeRegA:
			if hdr.Size < 0 || uint64(hdr.Size) > tr.UncompressedSize {
				return fmt.Errorf("archive entry %q size %d exceeds declared total %d", hdr.Name, hdr.Size, tr.UncompressedSize)
			}
			parent := filepath.Dir(target)
			if err := os.MkdirAll(parent, 0o755); err != nil {
				return err
			}
			if err := rejectSymlink(parent); err != nil {
				return err
			}
			// O_EXCL guarantees no pre-existing file or reparse point is overwritten.
			out, err := os.OpenFile(target, os.O_CREATE|os.O_WRONLY|os.O_EXCL, os.FileMode(hdr.Mode)&0o777|0o644)
			if err != nil {
				return err
			}
			remaining := int64(tr.UncompressedSize - written)
			n, copyErr := io.Copy(out, io.LimitReader(trReader, remaining+1))
			if copyErr == nil {
				// On disk before anything is activated from this tree.
				copyErr = SyncExtractedFile(out)
			}
			closeErr := out.Close()
			if copyErr != nil {
				return copyErr
			}
			if closeErr != nil {
				return closeErr
			}
			written += uint64(n)
			if written > tr.UncompressedSize {
				return fmt.Errorf("extracted bytes %d exceed declared uncompressed size %d", written, tr.UncompressedSize)
			}
			pct := int((written * 100) / tr.UncompressedSize)
			if pct > 99 {
				pct = 99
			}
			emit(pct)
		default:
			return fmt.Errorf("unsupported non-regular archive entry %q (type %d)", hdr.Name, hdr.Typeflag)
		}
	}

	if _, err := io.Copy(io.Discard, tee); err != nil {
		return err
	}
	var got [32]byte
	copy(got[:], hasher.Sum(nil))
	if !bytes.Equal(got[:], tr.PayloadSHA256[:]) {
		return fmt.Errorf("payload SHA-256 mismatch: expected %x, got %x", tr.PayloadSHA256, got)
	}
	if written != tr.UncompressedSize {
		return fmt.Errorf("payload uncompressed size mismatch: extracted %d, trailer declared %d", written, tr.UncompressedSize)
	}
	emit(100)
	return nil
}

// WriteVersionedInstall stages, verifies, and transactionally activates a
// versioned Zan layout under instDir. On ANY failure (including PreActivate or
// PostActivate hooks), existing installations and clean directories are rolled
// back so the previous version remains runnable/uninstallable and retries succeed.
func WriteVersionedInstall(exePath string, tr Trailer, instDir string, onProgress ProgressFunc, hooks *InstallHooks) (string, error) {
	if err := ValidateVersion(tr.Version); err != nil {
		return "", err
	}
	if err := ValidateInstallDir(instDir); err != nil {
		return "", err
	}

	// Remember whether instDir existed before us so we can clean up on fresh failure.
	_, statErr := os.Lstat(instDir)
	createdInstDir := errors.Is(statErr, os.ErrNotExist)

	if err := os.MkdirAll(instDir, 0o755); err != nil {
		return "", err
	}

	rootLockPath := filepath.Join(instDir, ".install.lock")
	rootLock, rootAcquired, err := state.TryLock(rootLockPath)
	if err != nil {
		if createdInstDir {
			_ = os.Remove(instDir)
		}
		return "", fmt.Errorf("acquire install root lock: %w", err)
	}
	if !rootAcquired {
		return "", errors.New("another Zan installation or update is already in progress")
	}
	removeRootLock := false
	defer func() {
		rootLock.Unlock()
		if removeRootLock {
			_ = os.Remove(rootLockPath)
		}
	}()

	var extLock *state.FileLock
	if hooks != nil && hooks.LockPath != "" && filepath.Clean(hooks.LockPath) != filepath.Clean(rootLockPath) {
		_ = os.MkdirAll(filepath.Dir(hooks.LockPath), 0o755)
		var extAcquired bool
		extLock, extAcquired, err = state.TryLock(hooks.LockPath)
		if err != nil {
			if createdInstDir {
				removeRootLock = true
				rootLock.Unlock()
				_ = os.Remove(rootLockPath)
				_ = os.Remove(instDir)
			}
			return "", fmt.Errorf("acquire install lock: %w", err)
		}
		if !extAcquired {
			return "", errors.New("another Zan installation or update is already in progress")
		}
		defer extLock.Unlock()
	}

	cleanupCreatedRoot := func() {
		if createdInstDir {
			if extLock != nil {
				extLock.Unlock()
			}
			rootLock.Unlock()
			_ = os.Remove(rootLockPath)
			_ = os.Remove(instDir)
		}
	}

	// Re-check ownership marker AND read prevManifest under the install-root lock.
	if err := ValidateInstallDir(instDir); err != nil {
		return "", err
	}
	prevManifest, hadPrevMarker, err := ReadMarker(instDir)
	if err != nil {
		return "", err
	}

	stageDir, err := os.MkdirTemp(instDir, ".zan-staging-*")
	if err != nil {
		return "", fmt.Errorf("create unique staging dir: %w", err)
	}
	cleanupStage := true
	defer func() {
		if cleanupStage {
			_ = os.RemoveAll(stageDir)
		}
	}()

	// Step 1: Verify payload SHA-256 & extract into isolated unique staging dir
	// BEFORE mutating any existing installation or legacy layout.
	var cancelCh <-chan struct{}
	if hooks != nil {
		cancelCh = hooks.CancelCh
	}
	if err := extractPayloadWithCancel(exePath, tr, stageDir, func(_ string, pct int) {
		if onProgress != nil {
			onProgress("Unpacking Zan "+tr.Version+"…", 10+(pct*72)/100)
		}
	}, cancelCh); err != nil {
		if createdInstDir {
			_ = os.RemoveAll(stageDir)
			cleanupStage = false
			cleanupCreatedRoot()
		}
		return "", err
	}

	// Verify essential payload binaries exist before activation.
	for _, req := range []string{"chrome.exe", "ZanLauncher.exe"} {
		st, err := os.Lstat(filepath.Join(stageDir, req))
		if err != nil || !st.Mode().IsRegular() {
			return "", fmt.Errorf("payload missing required file %s", req)
		}
	}
	// Settle where Uninstall.exe comes from while nothing live has been touched.
	ownUninstaller, err := payloadUninstaller(exePath, tr, stageDir)
	if err != nil {
		if createdInstDir {
			_ = os.RemoveAll(stageDir)
			cleanupStage = false
			cleanupCreatedRoot()
		}
		return "", err
	}

	if hooks != nil && hooks.PreActivate != nil {
		if onProgress != nil {
			onProgress("Applying sandbox permissions…", 84)
		}
		if err := hooks.PreActivate(stageDir); err != nil {
			if createdInstDir {
				_ = os.RemoveAll(stageDir)
				cleanupStage = false
				cleanupCreatedRoot()
			}
			return "", err
		}
	}

	// Final cancellation checkpoint BEFORE mutating the live installation.
	if cancelCh != nil {
		select {
		case <-cancelCh:
			if createdInstDir {
				_ = os.RemoveAll(stageDir)
				cleanupStage = false
				cleanupCreatedRoot()
			}
			return "", ErrInstallCancelled
		default:
		}
	}

	if onProgress != nil {
		onProgress("Activating Zan "+tr.Version+"…", 88)
	}

	appSubdir := "app-" + tr.Version
	finalAppDir := filepath.Join(instDir, appSubdir)

	// Capture rollback state for every root artifact we touch.
	prevCurrentBytes, errPrevCurrent := os.ReadFile(filepath.Join(instDir, "current.json"))
	hadPrevCurrent := errPrevCurrent == nil
	var prevPtr CurrentPointer
	if hadPrevCurrent {
		_ = json.Unmarshal(prevCurrentBytes, &prevPtr)
	}
	prevMarkerBytes, errPrevMarker := os.ReadFile(filepath.Join(instDir, MarkerFile))
	hadPrevMarkerBytes := errPrevMarker == nil

	prevOwned := ResolveOwned(prevManifest, hadPrevMarker)
	var backupAppDir string
	if _, err := os.Lstat(finalAppDir); err == nil {
		// Verify existing directory with same name is owned by `.zan-installed`
		// (never by `current.json` alone) before rotating & deleting it.
		if !prevOwned.AppDirs[appSubdir] {
			return "", fmt.Errorf("refusing to overwrite unowned existing directory %s", appSubdir)
		}
		tmpBak, err := os.MkdirTemp(instDir, ".zan-backup-*")
		if err != nil {
			return "", fmt.Errorf("prepare backup dir: %w", err)
		}
		_ = os.Remove(tmpBak)
		if err := os.Rename(finalAppDir, tmpBak); err != nil {
			return "", fmt.Errorf("rotate existing %s: %w", appSubdir, err)
		}
		backupAppDir = tmpBak
	}

	launcherDst := filepath.Join(instDir, "ZanLauncher.exe")
	launcherBackup := ""
	uninstDst := filepath.Join(instDir, "Uninstall.exe")
	uninstBackup := ""
	icoDst := filepath.Join(instDir, "zan.ico")
	icoBackup := ""

	rollback := func() {
		if hadPrevCurrent {
			_ = writeFileAtomic(filepath.Join(instDir, "current.json"), prevCurrentBytes)
		} else {
			_ = os.Remove(filepath.Join(instDir, "current.json"))
		}
		if hadPrevMarkerBytes {
			_ = writeFileAtomic(filepath.Join(instDir, MarkerFile), prevMarkerBytes)
		} else {
			_ = os.Remove(filepath.Join(instDir, MarkerFile))
		}
		if launcherBackup != "" {
			_ = os.Remove(launcherDst)
			_ = os.Rename(launcherBackup, launcherDst)
		} else if !hadPrevMarker {
			_ = os.Remove(launcherDst)
		}
		if uninstBackup != "" {
			_ = os.Remove(uninstDst)
			_ = os.Rename(uninstBackup, uninstDst)
		} else if !hadPrevMarker {
			_ = os.Remove(uninstDst)
		}
		if icoBackup != "" {
			_ = os.Remove(icoDst)
			_ = os.Rename(icoBackup, icoDst)
		} else if !hadPrevMarker {
			_ = os.Remove(icoDst)
		}
		_ = os.RemoveAll(finalAppDir)
		if backupAppDir != "" {
			_ = os.Rename(backupAppDir, finalAppDir)
		}
	}

	if err := os.Rename(stageDir, finalAppDir); err != nil {
		if backupAppDir != "" {
			_ = os.Rename(backupAppDir, finalAppDir)
		}
		return "", fmt.Errorf("activate %s: %w", appSubdir, err)
	}
	cleanupStage = false

	// Helper to back up an existing root file before replacing it.
	backupRootFile := func(dst string) (string, error) {
		if _, err := os.Lstat(dst); errors.Is(err, os.ErrNotExist) {
			return "", nil
		}
		bak := dst + ".zan-bak"
		_ = os.Remove(bak)
		if err := os.Rename(dst, bak); err != nil {
			return "", err
		}
		return bak, nil
	}

	launcherSrc := filepath.Join(finalAppDir, "ZanLauncher.exe")
	if bak, err := backupRootFile(launcherDst); err == nil {
		launcherBackup = bak
	} else {
		// On Windows a running ZanLauncher.exe may still be renamed even if locked;
		// if rename fails, abort cleanly and roll back.
		rollback()
		return "", fmt.Errorf("backup ZanLauncher.exe: %w", err)
	}
	if err := copyFile(launcherSrc, launcherDst); err != nil {
		rollback()
		return "", fmt.Errorf("install ZanLauncher.exe: %w", err)
	}

	ownedRootFiles := []string{"ZanLauncher.exe", "Uninstall.exe", "current.json"}
	icoSrc := filepath.Join(finalAppDir, "zan.ico")
	if _, err := os.Stat(icoSrc); err == nil {
		if bak, err := backupRootFile(icoDst); err == nil {
			icoBackup = bak
		}
		if err := copyFile(icoSrc, icoDst); err != nil {
			rollback()
			return "", fmt.Errorf("install zan.ico: %w", err)
		}
		ownedRootFiles = append(ownedRootFiles, "zan.ico")
	}

	// Uninstall.exe is the payload's own signed file in a signed installer, else
	// ONLY the lightweight Go stub prefix [0..tr.UIOffset] of this unsigned one.
	if bak, err := backupRootFile(uninstDst); err == nil {
		uninstBackup = bak
	}
	if ownUninstaller {
		uninstSrc := filepath.Join(finalAppDir, UninstallerName)
		if err = copyFile(uninstSrc, uninstDst); err == nil {
			// app-<version> must hash as the release tree does, or the updater
			// takes the full archive instead of a delta. A copy that cannot be
			// removed costs that one download; it is not worth failing the install.
			_ = os.Remove(uninstSrc)
		}
	} else {
		err = copyFilePrefix(exePath, uninstDst, int64(tr.UIOffset))
	}
	if err != nil {
		rollback()
		return "", fmt.Errorf("install Uninstall.exe: %w", err)
	}

	ptrBytes, err := json.Marshal(CurrentPointer{Version: tr.Version, AppDir: appSubdir})
	if err != nil {
		rollback()
		return "", err
	}
	if err := writeFileAtomic(filepath.Join(instDir, "current.json"), append(ptrBytes, '\n')); err != nil {
		rollback()
		return "", err
	}

	// Merge previously owned app-* dirs strictly from `.zan-installed` (never
	// absorbing unowned names from `current.json`) so uninstall cleans only Zan dirs.
	ownedDirsSet := map[string]bool{appSubdir: true}
	for d := range prevOwned.AppDirs {
		ownedDirsSet[d] = true
	}
	ownedDirs := make([]string, 0, len(ownedDirsSet))
	for d := range ownedDirsSet {
		ownedDirs = append(ownedDirs, d)
	}
	ownedStaging := make([]string, 0, len(prevOwned.StagingDirs))
	for d := range prevOwned.StagingDirs {
		ownedStaging = append(ownedStaging, d)
	}
	manifest := InstallManifest{
		Format:           "zan-manifest-v1",
		Version:          tr.Version,
		AppDir:           appSubdir,
		OwnedAppDirs:     ownedDirs,
		OwnedStagingDirs: ownedStaging,
		OwnedRootFiles:   ownedRootFiles,
		DesktopShortcut:  hooks != nil && hooks.DesktopShortcut,
	}
	manifestBytes, err := json.MarshalIndent(manifest, "", "  ")
	if err != nil {
		rollback()
		return "", err
	}
	if err := writeFileAtomic(filepath.Join(instDir, MarkerFile), append(manifestBytes, '\n')); err != nil {
		rollback()
		return "", err
	}

	if hooks != nil && hooks.PostActivate != nil {
		if onProgress != nil {
			onProgress("Registering Windows integration…", 94)
		}
		if err := hooks.PostActivate(instDir, finalAppDir); err != nil {
			rollback()
			return "", err
		}
	}

	// Everything succeeded — now it is safe to delete backups.
	if backupAppDir != "" {
		_ = os.RemoveAll(backupAppDir)
	}
	if launcherBackup != "" {
		_ = os.Remove(launcherBackup)
	}
	if uninstBackup != "" {
		_ = os.Remove(uninstBackup)
	}
	if icoBackup != "" {
		_ = os.Remove(icoBackup)
	}
	return finalAppDir, nil
}

// RecordOwnedVersion records a version activated by the auto-updater into
// `.zan-installed` (`zan-manifest-v1`) so subsequent launcher cleanup and
// uninstall share one authoritative version-ownership manifest with the
// standalone installer.
func RecordOwnedVersion(instDir, version, appDir string) error {
	return RecordOwnedVersionAndDropStaging(instDir, version, appDir, "")
}

// RecordOwnedVersionAndDropStaging atomically records an activated `app-<ver>`
// AND removes `dropStagingDir` from `OwnedStagingDirs` in ONE single
// `.zan-installed` write so promotion can never succeed with a dangling staging
// entry.
func RecordOwnedVersionAndDropStaging(instDir, version, appDir, dropStagingDir string) error {
	if err := ValidateVersion(version); err != nil {
		return err
	}
	if appDir == "" || !strings.HasPrefix(appDir, "app-") || strings.ContainsAny(appDir, `/\`) {
		return fmt.Errorf("invalid appDir %q", appDir)
	}
	prev, hadMarker, err := ReadMarker(instDir)
	if err != nil {
		return err
	}
	prevOwned := ResolveOwned(prev, hadMarker)
	ownedSet := map[string]bool{appDir: true}
	for d := range prevOwned.AppDirs {
		ownedSet[d] = true
	}
	owned := make([]string, 0, len(ownedSet))
	for d := range ownedSet {
		owned = append(owned, d)
	}
	ownedStaging := make([]string, 0, len(prevOwned.StagingDirs))
	for d := range prevOwned.StagingDirs {
		if dropStagingDir != "" && d == dropStagingDir {
			continue
		}
		ownedStaging = append(ownedStaging, d)
	}

	manifest := InstallManifest{
		Format:           "zan-manifest-v1",
		Version:          version,
		AppDir:           appDir,
		OwnedAppDirs:     owned,
		OwnedStagingDirs: ownedStaging,
		OwnedRootFiles:   prev.OwnedRootFiles,
		DesktopShortcut:  prev.DesktopShortcut,
	}
	if len(manifest.OwnedRootFiles) == 0 {
		manifest.OwnedRootFiles = []string{"ZanLauncher.exe", "Uninstall.exe", "zan.ico", "current.json"}
	}
	b, err := json.MarshalIndent(manifest, "", "  ")
	if err != nil {
		return err
	}
	return writeFileAtomic(filepath.Join(instDir, MarkerFile), append(b, '\n'))
}

func isValidStagingDirName(name string) bool {
	if !strings.HasPrefix(name, ".staging-app-") || len(name) <= len(".staging-app-") {
		return false
	}
	if strings.ContainsAny(name, `/\`) || name == "." || name == ".." || strings.Contains(name, "..") {
		return false
	}
	return true
}

// RecordOwnedStagingDir records a Zan-created `.staging-app-*` directory in
// `.zan-installed` (`zan-manifest-v1`) so launcher cleanup and uninstall only
// delete staging directories explicitly owned by Zan.
func RecordOwnedStagingDir(instDir, stagingDir string) error {
	if !isValidStagingDirName(stagingDir) {
		return fmt.Errorf("invalid stagingDir %q", stagingDir)
	}
	prev, hadMarker, err := ReadMarker(instDir)
	if err != nil {
		return err
	}
	if !hadMarker {
		return nil
	}
	if prev.Format != "zan-manifest-v1" {
		// Upgrade legacy `zan=<version>` marker atomically on first staging
		// registration ONLY when the legacy version can be represented cleanly
		// in `zan-manifest-v1`; otherwise refuse and preserve the original marker.
		if err := ValidateVersion(prev.Version); err != nil {
			return fmt.Errorf("cannot migrate legacy marker version %q to zan-manifest-v1: %w", prev.Version, err)
		}
		prevOwned := ResolveOwned(prev, true)
		ownedApps := make([]string, 0, len(prevOwned.AppDirs))
		for d := range prevOwned.AppDirs {
			ownedApps = append(ownedApps, d)
		}
		appDir := "app-" + prev.Version
		prev = InstallManifest{
			Format:         "zan-manifest-v1",
			Version:        prev.Version,
			AppDir:         appDir,
			OwnedAppDirs:   ownedApps,
			OwnedRootFiles: []string{"ZanLauncher.exe", "Uninstall.exe", "zan.ico", "current.json"},
		}
	}
	for _, d := range prev.OwnedStagingDirs {
		if d == stagingDir {
			return nil
		}
	}
	prev.OwnedStagingDirs = append(prev.OwnedStagingDirs, stagingDir)
	b, err := json.MarshalIndent(prev, "", "  ")
	if err != nil {
		return err
	}
	return writeFileAtomic(filepath.Join(instDir, MarkerFile), append(b, '\n'))
}

// UnrecordOwnedStagingDir removes a completed or cleaned `.staging-app-*`
// directory from `.zan-installed` (`zan-manifest-v1`).
func UnrecordOwnedStagingDir(instDir, stagingDir string) error {
	if !isValidStagingDirName(stagingDir) {
		return nil
	}
	prev, hadMarker, err := ReadMarker(instDir)
	if err != nil || !hadMarker || prev.Format != "zan-manifest-v1" {
		return err
	}
	filtered := prev.OwnedStagingDirs[:0]
	removed := false
	for _, d := range prev.OwnedStagingDirs {
		if d == stagingDir {
			removed = true
			continue
		}
		filtered = append(filtered, d)
	}
	if !removed {
		return nil
	}
	prev.OwnedStagingDirs = filtered
	b, err := json.MarshalIndent(prev, "", "  ")
	if err != nil {
		return err
	}
	return writeFileAtomic(filepath.Join(instDir, MarkerFile), append(b, '\n'))
}

// UnrecordOwnedAppDir removes a deleted old `app-*` directory from
// `.zan-installed` (`zan-manifest-v1`) so a future user-created folder with
// the same name is never mistaken for Zan-owned.
func UnrecordOwnedAppDir(instDir, appDir string) error {
	if !strings.HasPrefix(appDir, "app-") || strings.ContainsAny(appDir, `/\`) {
		return nil
	}
	prev, hadMarker, err := ReadMarker(instDir)
	if err != nil || !hadMarker || prev.Format != "zan-manifest-v1" {
		return err
	}
	if prev.AppDir == appDir {
		return nil
	}
	filtered := prev.OwnedAppDirs[:0]
	removed := false
	for _, d := range prev.OwnedAppDirs {
		if d == appDir {
			removed = true
			continue
		}
		filtered = append(filtered, d)
	}
	if !removed {
		return nil
	}
	prev.OwnedAppDirs = filtered
	b, err := json.MarshalIndent(prev, "", "  ")
	if err != nil {
		return err
	}
	return writeFileAtomic(filepath.Join(instDir, MarkerFile), append(b, '\n'))
}

// ReaddOwnedAppDir restores an `app-*` directory into `.zan-installed`'s
// `OwnedAppDirs` without changing `Version` or `AppDir` (used when deletion
// fails partway after unrecording).
func ReaddOwnedAppDir(instDir, appDir string) error {
	if !isValidOwnedAppDir(appDir) {
		return nil
	}
	prev, hadMarker, err := ReadMarker(instDir)
	if err != nil || !hadMarker || prev.Format != "zan-manifest-v1" {
		return err
	}
	for _, d := range prev.OwnedAppDirs {
		if d == appDir {
			return nil
		}
	}
	prev.OwnedAppDirs = append(prev.OwnedAppDirs, appDir)
	b, err := json.MarshalIndent(prev, "", "  ")
	if err != nil {
		return err
	}
	return writeFileAtomic(filepath.Join(instDir, MarkerFile), append(b, '\n'))
}

// CleanupOwnedFiles removes ONLY exact manifest-recorded Zan directories and
// root files after verifying the `.zan-installed` ownership marker.
func CleanupOwnedFiles(instDir string) error {
	return CleanupOwnedFilesWithHook(instDir, "", nil)
}

// CleanupOwnedFilesWithHook acquires the shared install/apply lock, verifies
// `.zan-installed`, removes exact owned payload dirs & root files, runs
// `beforeRemoveMarker` (e.g. HKCU registry unregistration), and ONLY removes
// `.zan-installed` after EVERY step succeeds so retries stay possible on failure.
func CleanupOwnedFilesWithHook(instDir, lockPath string, beforeRemoveMarker func() error) error {
	if fi, err := os.Lstat(instDir); err != nil || !fi.IsDir() {
		return fmt.Errorf("install directory %q is not accessible", instDir)
	}
	// P2: Reject directories that do not contain `.zan-installed` BEFORE creating
	// `.install.lock` so unrelated directories are left completely untouched.
	// Marker ownership is still re-verified authoritatively inside the lock below.
	if _, err := os.Lstat(filepath.Join(instDir, MarkerFile)); err != nil {
		return fmt.Errorf("refusing to uninstall %q: %s marker not found", instDir, MarkerFile)
	}
	// P1/P2: Always acquire the install-root lock BEFORE reading `.zan-installed`
	// so cross-profile updaters and SFX uninstall share one root mutex, and
	// remove `.install.lock` on clean uninstall so empty install roots disappear.
	rootLockPath := filepath.Join(instDir, ".install.lock")
	rootLock, rootAcquired, err := state.TryLock(rootLockPath)
	if err != nil {
		return fmt.Errorf("acquire install root lock: %w", err)
	}
	if !rootAcquired {
		return errors.New("another Zan installation or update is currently in progress")
	}
	removeRootLock := false
	defer func() {
		rootLock.Unlock()
		if removeRootLock {
			_ = os.Remove(rootLockPath)
		}
	}()

	if lockPath != "" && filepath.Clean(lockPath) != filepath.Clean(rootLockPath) {
		_ = os.MkdirAll(filepath.Dir(lockPath), 0o755)
		extLock, acquired, err := state.TryLock(lockPath)
		if err != nil {
			return fmt.Errorf("acquire uninstall lock: %w", err)
		}
		if !acquired {
			return errors.New("another Zan installation or update is currently in progress")
		}
		defer extLock.Unlock()
	}

	manifest, err := VerifyOwnedInstall(instDir)
	if err != nil {
		return err
	}
	owned := ResolveOwned(manifest, true)
	if liveDir, err := HasActiveStagingLock(instDir, owned); err != nil {
		return fmt.Errorf("inspect staging lock: %w", err)
	} else if liveDir != "" {
		return fmt.Errorf("cannot uninstall while update download is active (%s)", liveDir)
	}

	// Collect exact owned app-* and recorded .staging-app-* directories strictly
	// from `.zan-installed` (never from `current.json`).
	dirSet := map[string]bool{}
	for d := range owned.AppDirs {
		dirSet[d] = true
	}
	for d := range owned.StagingDirs {
		dirSet[d] = true
	}

	var errs []string
	for d := range dirSet {
		full := filepath.Join(instDir, d)
		if err := rejectSymlink(full); err != nil {
			errs = append(errs, err.Error())
			continue
		}
		if err := os.RemoveAll(full); err != nil && !errors.Is(err, os.ErrNotExist) {
			errs = append(errs, fmt.Sprintf("remove %s: %v", d, err))
		}
		if strings.HasPrefix(d, ".staging-app-") {
			_ = os.Remove(full + ".lock")
		}
	}

	rootFiles := map[string]bool{
		"ZanLauncher.exe":     true,
		"ZanLauncher.exe.old": true,
		"zan.ico":             true,
		"current.json":        true,
	}
	for _, f := range manifest.OwnedRootFiles {
		if f != "Uninstall.exe" && !strings.ContainsAny(f, `/\`) && f != ".." && f != "." {
			rootFiles[f] = true
		}
	}
	for f := range rootFiles {
		full := filepath.Join(instDir, f)
		if err := os.Remove(full); err != nil && !errors.Is(err, os.ErrNotExist) {
			errs = append(errs, fmt.Sprintf("remove %s: %v", f, err))
		}
	}

	if len(errs) > 0 {
		return fmt.Errorf("cannot complete uninstall (close running Zan windows and retry): %s", strings.Join(errs, "; "))
	}

	if beforeRemoveMarker != nil {
		if err := beforeRemoveMarker(); err != nil {
			return err
		}
	}

	// Only remove the ownership marker AFTER all owned payloads & registry cleanup succeeded.
	if err := os.Remove(filepath.Join(instDir, MarkerFile)); err != nil && !errors.Is(err, os.ErrNotExist) {
		return fmt.Errorf("remove %s: %w", MarkerFile, err)
	}
	removeRootLock = true
	return nil
}

type countingWriter struct {
	w io.Writer
	n uint64
}

func (c *countingWriter) Write(p []byte) (int, error) {
	n, err := c.w.Write(p)
	c.n += uint64(n)
	return n, err
}

func copyFile(src, dst string) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	tmp := dst + ".tmp"
	out, err := os.Create(tmp)
	if err != nil {
		return err
	}
	if _, err := io.Copy(out, in); err != nil {
		_ = out.Close()
		_ = os.Remove(tmp)
		return err
	}
	if err := out.Close(); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	return os.Rename(tmp, dst)
}

func copyFilePrefix(src, dst string, n int64) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	tmp := dst + ".tmp"
	out, err := os.Create(tmp)
	if err != nil {
		return err
	}
	if _, err := io.CopyN(out, in, n); err != nil {
		_ = out.Close()
		_ = os.Remove(tmp)
		return err
	}
	if err := out.Close(); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	return os.Rename(tmp, dst)
}

func writeFileAtomic(dst string, data []byte) error {
	f, err := os.CreateTemp(filepath.Dir(dst), filepath.Base(dst)+".tmp-*")
	if err != nil {
		return err
	}
	tmp := f.Name()
	if _, err := f.Write(data); err != nil {
		_ = f.Close()
		_ = os.Remove(tmp)
		return err
	}
	if err := f.Chmod(0o644); err != nil {
		_ = f.Close()
		_ = os.Remove(tmp)
		return err
	}
	if err := f.Close(); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	if err := os.Rename(tmp, dst); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	return nil
}
