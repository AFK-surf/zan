//go:build windows

package platform

import (
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"unsafe"
)

const (
	winFileAttrReparse           = 0x0400
	winFileAttrDir               = 0x0010
	winFlagOpenReparse           = 0x00200000
	winFlagBackupSemantics       = 0x02000000
	winReadControl               = 0x00020000
	winAllowedNonAdminRXMask     = 0xA01200A9 // GENERIC_READ|GENERIC_EXECUTE|SYNCHRONIZE|READ_CONTROL|FILE_READ_*|FILE_EXECUTE
	winAllowedParentNonAdminMask = 0xA01201BF // RX + standard ProgramData create-subdir/write-ea/attr; blocks DELETE/FILE_DELETE_CHILD/WRITE_DAC/WRITE_OWNER/GENERIC_WRITE/ALL
	winInheritOnlyAce            = 0x08
	winTrustedInstallerSID       = "S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464"
	winAdminOnlySDDL             = "O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
)

type winGUID struct {
	Data1        uint32
	Data2, Data3 uint16
	Data4        [8]byte
}
type winAclSizeInfo struct{ AceCount, AclBytesInUse, AclBytesFree uint32 }
type winAceHeader struct {
	AceType, AceFlags uint8
	AceSize           uint16
}
type winAccessAllowedAce struct {
	Header         winAceHeader
	Mask, SidStart uint32
}
type ntUnicodeString struct {
	Length, MaximumLength uint16
	_                     uint32
	Buffer                *uint16
}
type ntObjectAttributes struct {
	Length        uint32
	_             uint32
	RootDirectory syscall.Handle
	ObjectName    *ntUnicodeString
	Attributes    uint32
	_             uint32
	SD, SQOS      uintptr
}
type ntIOStatusBlock struct{ Status, Information uintptr }
type shellExecuteInfoW struct {
	cbSize, fMask                             uint32
	hwnd                                      uintptr
	lpVerb, lpFile, lpParameters, lpDirectory *uint16
	nShow                                     int32
	hInstApp, lpIDList                        uintptr
	lpClass                                   *uint16
	hkeyClass                                 uintptr
	dwHotKey                                  uint32
	hIconOrMonitor, hProcess                  uintptr
}

var (
	folderIDProgramFilesX64 = winGUID{0x6D809377, 0x6AF0, 0x444B, [8]byte{0x89, 0x57, 0xA3, 0x77, 0x3F, 0x02, 0x20, 0x0E}}
	folderIDProgramData     = winGUID{0x62AB5D82, 0xFDC1, 0x4DC3, [8]byte{0xA9, 0xDD, 0x07, 0x0D, 0x1D, 0x49, 0x5D, 0x97}}

	modShell32Machine          = syscall.NewLazyDLL("shell32.dll")
	modOle32Machine            = syscall.NewLazyDLL("ole32.dll")
	modAdvapi32Machine         = syscall.NewLazyDLL("advapi32.dll")
	modNtdllMachine            = syscall.NewLazyDLL("ntdll.dll")
	procIsUserAnAdmin          = modShell32Machine.NewProc("IsUserAnAdmin")
	procSHGetKnownFolderPath   = modShell32Machine.NewProc("SHGetKnownFolderPath")
	procShellExecuteExW        = modShell32Machine.NewProc("ShellExecuteExW")
	procCoTaskMemFree          = modOle32Machine.NewProc("CoTaskMemFree")
	procNtCreateFile           = modNtdllMachine.NewProc("NtCreateFile")
	procCreateDirectoryW       = modKernel32Win.NewProc("CreateDirectoryW")
	procMoveFileExW            = modKernel32Win.NewProc("MoveFileExW")
	procGetFileType            = modKernel32Win.NewProc("GetFileType")
	procGetDriveTypeW          = modKernel32Win.NewProc("GetDriveTypeW")
	procQueryDosDeviceW        = modKernel32Win.NewProc("QueryDosDeviceW")
	procGetFinalPathNameByHdlW = modKernel32Win.NewProc("GetFinalPathNameByHandleW")
	procLocalFree              = modKernel32Win.NewProc("LocalFree")
	procConvertStringSDToSDW   = modAdvapi32Machine.NewProc("ConvertStringSecurityDescriptorToSecurityDescriptorW")
	procGetSecurityInfo        = modAdvapi32Machine.NewProc("GetSecurityInfo")
	procGetAclInformation      = modAdvapi32Machine.NewProc("GetAclInformation")
	procGetAce                 = modAdvapi32Machine.NewProc("GetAce")
	procConvertSidToStringSidW = modAdvapi32Machine.NewProc("ConvertSidToStringSidW")
)

func IsCurrentProcessAdmin() bool { r, _, _ := procIsUserAnAdmin.Call(); return r != 0 }

func knownFolderPath(id *winGUID) (string, error) {
	var p *uint16
	if hr, _, _ := procSHGetKnownFolderPath.Call(uintptr(unsafe.Pointer(id)), 0, 0, uintptr(unsafe.Pointer(&p))); hr != 0 || p == nil {
		return "", fmt.Errorf("SHGetKnownFolderPath failed: 0x%x", hr)
	}
	defer procCoTaskMemFree.Call(uintptr(unsafe.Pointer(p)))
	return utf16PtrToString(p), nil
}

func utf16PtrToString(p *uint16) string {
	var u16 []uint16
	for i := uintptr(0); ; i += 2 {
		ch := *(*uint16)(unsafe.Add(unsafe.Pointer(p), i))
		if ch == 0 {
			return syscall.UTF16ToString(u16)
		}
		u16 = append(u16, ch)
	}
}

func KnownProgramFilesX64() (string, error) { return knownFolderPath(&folderIDProgramFilesX64) }
func KnownProgramData() (string, error)     { return knownFolderPath(&folderIDProgramData) }
func isAdminSID(sid string) bool            { return sid == "S-1-5-18" || sid == "S-1-5-32-544" || sid == winTrustedInstallerSID }

func sidToString(pSid uintptr) (string, error) {
	var pStr *uint16
	if ok, _, err := procConvertSidToStringSidW.Call(pSid, uintptr(unsafe.Pointer(&pStr))); ok == 0 || pStr == nil {
		return "", fmt.Errorf("ConvertSidToStringSidW failed: %w", err)
	}
	defer procLocalFree.Call(uintptr(unsafe.Pointer(pStr)))
	return utf16PtrToString(pStr), nil
}

func withAdminSA(fn func(*syscall.SecurityAttributes) error) error {
	sddl, err := syscall.UTF16PtrFromString(winAdminOnlySDDL)
	if err != nil {
		return err
	}
	var pSD uintptr
	if ok, _, err := procConvertStringSDToSDW.Call(uintptr(unsafe.Pointer(sddl)), 1, uintptr(unsafe.Pointer(&pSD)), 0); ok == 0 || pSD == 0 {
		return fmt.Errorf("ConvertStringSecurityDescriptorToSecurityDescriptorW failed: %w", err)
	}
	defer procLocalFree.Call(pSD)
	sa := syscall.SecurityAttributes{Length: uint32(unsafe.Sizeof(syscall.SecurityAttributes{})), SecurityDescriptor: pSD}
	return fn(&sa)
}

func inspectRegularDiskHandle(h syscall.Handle, label string) error {
	if ft, _, _ := procGetFileType.Call(uintptr(h)); uint32(ft) != 1 {
		return fmt.Errorf("%q is not a local disk file (type=%d)", label, uint32(ft))
	}
	var info syscall.ByHandleFileInformation
	if err := syscall.GetFileInformationByHandle(h, &info); err != nil {
		return fmt.Errorf("inspect handle %q: %w", label, err)
	}
	if info.FileAttributes&(winFileAttrReparse|winFileAttrDir) != 0 {
		return fmt.Errorf("refusing reparse point or directory %q", label)
	}
	return nil
}

func openDirHandleNoFollow(dir string) (syscall.Handle, error) {
	u16, err := syscall.UTF16PtrFromString(dir)
	if err != nil {
		return 0, err
	}
	h, err := syscall.CreateFile(u16, winReadControl,
		syscall.FILE_SHARE_READ|syscall.FILE_SHARE_WRITE|syscall.FILE_SHARE_DELETE,
		nil, syscall.OPEN_EXISTING, winFlagOpenReparse|winFlagBackupSemantics, 0)
	if err != nil {
		return 0, fmt.Errorf("open directory %q: %w", dir, err)
	}
	var info syscall.ByHandleFileInformation
	if err := syscall.GetFileInformationByHandle(h, &info); err != nil ||
		info.FileAttributes&winFileAttrReparse != 0 || info.FileAttributes&winFileAttrDir == 0 {
		_ = syscall.CloseHandle(h)
		return 0, fmt.Errorf("refusing reparse point or non-directory %q", dir)
	}
	return h, nil
}

// verifyHandleSecurity inspects an opened handle (GetSecurityInfo) to verify admin
// ownership and DACL boundaries without name-to-handle TOCTOU.
func verifyHandleSecurity(h syscall.Handle, label string, allowedNonAdminMask uint32, ignoreInheritOnly bool) error {
	var pOwner, pDacl, pSD uintptr
	if rc, _, _ := procGetSecurityInfo.Call(uintptr(h), 1, 5, uintptr(unsafe.Pointer(&pOwner)), 0, uintptr(unsafe.Pointer(&pDacl)), 0, uintptr(unsafe.Pointer(&pSD))); rc != 0 {
		return fmt.Errorf("GetSecurityInfo(%s) failed: %d", label, rc)
	}
	defer procLocalFree.Call(pSD)
	if pOwner == 0 || pDacl == 0 {
		return fmt.Errorf("refusing %q with NULL owner or NULL DACL", label)
	}
	if ownerSID, err := sidToString(pOwner); err != nil || !isAdminSID(ownerSID) {
		return fmt.Errorf("refusing %q with non-admin owner %q", label, ownerSID)
	}
	var aclInfo winAclSizeInfo
	if ok, _, err := procGetAclInformation.Call(pDacl, uintptr(unsafe.Pointer(&aclInfo)), uintptr(unsafe.Sizeof(aclInfo)), 2); ok == 0 {
		return fmt.Errorf("GetAclInformation(%s) failed: %w", label, err)
	}
	for i := uint32(0); i < aclInfo.AceCount; i++ {
		var pAce *winAccessAllowedAce
		if ok, _, err := procGetAce.Call(pDacl, uintptr(i), uintptr(unsafe.Pointer(&pAce))); ok == 0 || pAce == nil {
			return fmt.Errorf("GetAce(%s, %d) failed: %w", label, i, err)
		}
		if pAce.Header.AceType == 1 || (ignoreInheritOnly && (pAce.Header.AceFlags&winInheritOnlyAce) != 0) {
			continue
		}
		if pAce.Header.AceType != 0 {
			return fmt.Errorf("refusing %q with unsupported ACE type %d", label, pAce.Header.AceType)
		}
		sid, err := sidToString(uintptr(unsafe.Pointer(&pAce.SidStart)))
		if err != nil {
			return fmt.Errorf("refusing %q with unreadable ACE SID: %w", label, err)
		}
		if !isAdminSID(sid) && (pAce.Mask&^allowedNonAdminMask) != 0 {
			return fmt.Errorf("refusing %q granting access (0x%08x) to non-admin SID %q", label, pAce.Mask, sid)
		}
	}
	return nil
}

func verifyAdminOnlyDir(dir string, allowedNonAdminMask uint32, ignoreInheritOnly bool) error {
	h, err := openDirHandleNoFollow(dir)
	if err != nil {
		return err
	}
	defer syscall.CloseHandle(h)
	return verifyHandleSecurity(h, dir, allowedNonAdminMask, ignoreInheritOnly)
}

func createAdminOnlyDirAtomic(dir string, allowedNonAdminMask uint32) error {
	dirU16, err := syscall.UTF16PtrFromString(dir)
	if err != nil {
		return err
	}
	return withAdminSA(func(sa *syscall.SecurityAttributes) error {
		created, _, callErr := procCreateDirectoryW.Call(uintptr(unsafe.Pointer(dirU16)), uintptr(unsafe.Pointer(sa)))
		if created != 0 {
			return verifyAdminOnlyDir(dir, allowedNonAdminMask, false)
		}
		if errno, ok := callErr.(syscall.Errno); ok && uint32(errno) == 183 {
			return verifyAdminOnlyDir(dir, allowedNonAdminMask, false)
		}
		return fmt.Errorf("CreateDirectoryW(%s) failed: %w", dir, callErr)
	})
}

// EnsureAdminUpdaterDataDir verifies parentRoot (non-reparse, admin-owned, non-admin
// cannot delete/replace entries), then creates or verifies zanDir and updaterDir.
func EnsureAdminUpdaterDataDir(parentRoot, zanDir, updaterDir string) error {
	if !IsCurrentProcessAdmin() {
		return ErrNotElevated
	}
	if err := verifyAdminOnlyDir(parentRoot, winAllowedParentNonAdminMask, true); err != nil {
		return fmt.Errorf("unsafe parent directory %q: %w", parentRoot, err)
	}
	if err := createAdminOnlyDirAtomic(zanDir, winAllowedNonAdminRXMask); err != nil {
		return err
	}
	return createAdminOnlyDirAtomic(updaterDir, 0)
}

// AcquireMachineUpdateLock acquires an exclusive, admin-only file lock inside the
// already-verified updaterDir so standard users cannot squat or DoS machine updates.
func AcquireMachineUpdateLock(updaterDir string) (func(), error) {
	if !IsCurrentProcessAdmin() {
		return nil, ErrNotElevated
	}
	if err := verifyAdminOnlyDir(updaterDir, 0, false); err != nil {
		return nil, err
	}
	lockPath := filepath.Join(updaterDir, "apply.lock")
	u16, err := syscall.UTF16PtrFromString(lockPath)
	if err != nil {
		return nil, err
	}
	var h syscall.Handle
	err = withAdminSA(func(sa *syscall.SecurityAttributes) error {
		var openErr error
		h, openErr = syscall.CreateFile(u16, syscall.GENERIC_READ|syscall.GENERIC_WRITE|winReadControl, 0,
			sa, syscall.OPEN_ALWAYS, syscall.FILE_ATTRIBUTE_NORMAL|winFlagOpenReparse, 0)
		if openErr != nil {
			if errno, ok := openErr.(syscall.Errno); ok && (uint32(errno) == 32 || uint32(errno) == 33) {
				return ErrMachineUpdateBusy
			}
			return fmt.Errorf("open machine lock %q: %w", lockPath, openErr)
		}
		return nil
	})
	if err != nil {
		return nil, err
	}
	if err := inspectRegularDiskHandle(h, lockPath); err != nil {
		_ = syscall.CloseHandle(h)
		return nil, err
	}
	if err := verifyHandleSecurity(h, lockPath, 0, false); err != nil {
		_ = syscall.CloseHandle(h)
		return nil, err
	}
	return func() { _ = syscall.CloseHandle(h) }, nil
}

// CreateAdminPrivateDir creates a fresh random subdirectory inside a verified admin-only baseDir.
func CreateAdminPrivateDir(baseDir string) (string, error) {
	if !IsCurrentProcessAdmin() {
		return "", ErrNotElevated
	}
	if err := verifyAdminOnlyDir(baseDir, 0, false); err != nil {
		return "", err
	}
	var rnd [12]byte
	if _, err := rand.Read(rnd[:]); err != nil {
		return "", err
	}
	dir := filepath.Join(baseDir, "apply-"+hex.EncodeToString(rnd[:]))
	if err := createAdminOnlyDirAtomic(dir, 0); err != nil {
		return "", err
	}
	return dir, nil
}

// readAdminProtectedFile opens path without following reparse points, verifies
// admin ownership + admin-only DACL on the opened handle, and performs a bounded read.
func readAdminProtectedFile(path string, maxBytes int64) ([]byte, error) {
	clean := filepath.Clean(path)
	u16, err := syscall.UTF16PtrFromString(clean)
	if err != nil {
		return nil, err
	}
	h, err := syscall.CreateFile(u16, syscall.GENERIC_READ|winReadControl, syscall.FILE_SHARE_READ,
		nil, syscall.OPEN_EXISTING, syscall.FILE_ATTRIBUTE_NORMAL|winFlagOpenReparse, 0)
	if err != nil {
		if errno, ok := err.(syscall.Errno); ok && (uint32(errno) == 2 || uint32(errno) == 3) {
			return nil, os.ErrNotExist
		}
		return nil, fmt.Errorf("open protected file %q: %w", clean, err)
	}
	if err := inspectRegularDiskHandle(h, clean); err != nil {
		_ = syscall.CloseHandle(h)
		return nil, err
	}
	if err := verifyHandleSecurity(h, clean, 0, false); err != nil {
		_ = syscall.CloseHandle(h)
		return nil, err
	}
	f := os.NewFile(uintptr(h), clean)
	defer f.Close()
	raw, err := io.ReadAll(io.LimitReader(f, maxBytes+1))
	if err != nil || int64(len(raw)) > maxBytes {
		return nil, fmt.Errorf("read protected file %q: err=%v len=%d", clean, err, len(raw))
	}
	return raw, nil
}

func writeAdminProtectedFileAtomic(path string, data []byte) error {
	var rnd [8]byte
	if _, err := rand.Read(rnd[:]); err != nil {
		return err
	}
	tmpPath := filepath.Join(filepath.Dir(path), ".wm-"+hex.EncodeToString(rnd[:])+".tmp")
	tmpU16, err := syscall.UTF16PtrFromString(tmpPath)
	if err != nil {
		return err
	}
	dstU16, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return err
	}
	return withAdminSA(func(sa *syscall.SecurityAttributes) error {
		h, err := syscall.CreateFile(tmpU16, syscall.GENERIC_WRITE, 0,
			sa, syscall.CREATE_NEW, syscall.FILE_ATTRIBUTE_NORMAL|winFlagOpenReparse, 0)
		if err != nil {
			return fmt.Errorf("create protected temp %q: %w", tmpPath, err)
		}
		f := os.NewFile(uintptr(h), tmpPath)
		ok := false
		defer func() {
			if !ok {
				_ = f.Close()
				_ = os.Remove(tmpPath)
			}
		}()
		if _, err := f.Write(data); err != nil {
			return err
		}
		if err := f.Sync(); err != nil {
			return err
		}
		if err := f.Close(); err != nil {
			return err
		}
		if r, _, callErr := procMoveFileExW.Call(uintptr(unsafe.Pointer(tmpU16)), uintptr(unsafe.Pointer(dstU16)), 9); r == 0 {
			return fmt.Errorf("MoveFileExW(%s -> %s) failed: %w", tmpPath, path, callErr)
		}
		ok = true
		return nil
	})
}

func verifyLocalDriveRoot(driveRoot string) error {
	u16, err := syscall.UTF16PtrFromString(driveRoot)
	if err != nil {
		return fmt.Errorf("%w: %v", ErrInvalidCandidate, err)
	}
	if dt, _, _ := procGetDriveTypeW.Call(uintptr(unsafe.Pointer(u16))); uint32(dt) <= 1 || uint32(dt) == 4 {
		return fmt.Errorf("%w: refusing remote or unknown drive %q (type=%d)", ErrInvalidCandidate, driveRoot, uint32(dt))
	}
	return nil
}

func ntOpenRelative(root syscall.Handle, name string, isDir bool, obs func(syscall.Handle, string, bool)) (syscall.Handle, error) {
	if obs != nil {
		obs(root, name, isDir)
	}
	u16, err := syscall.UTF16FromString(name)
	if err != nil || len(u16) == 0 {
		return 0, fmt.Errorf("invalid path component %q", name)
	}
	byteLen := uint16((len(u16) - 1) * 2)
	us := ntUnicodeString{Length: byteLen, MaximumLength: byteLen + 2, Buffer: &u16[0]}
	oa := ntObjectAttributes{Length: uint32(unsafe.Sizeof(ntObjectAttributes{})), RootDirectory: root, ObjectName: &us, Attributes: 0x40}
	var h syscall.Handle
	var iosb ntIOStatusBlock
	access, share, opts := uint32(syscall.GENERIC_READ|0x00100000), uint32(syscall.FILE_SHARE_READ), uint32(0x00200060) // NON_DIR|OPEN_REPARSE|SYNC_IO
	if isDir {
		access, share, opts = 0x001000A0, syscall.FILE_SHARE_READ|syscall.FILE_SHARE_WRITE|syscall.FILE_SHARE_DELETE, 0x00200021 // DIR|OPEN_REPARSE|SYNC_IO
	}
	if st, _, _ := procNtCreateFile.Call(uintptr(unsafe.Pointer(&h)), uintptr(access), uintptr(unsafe.Pointer(&oa)),
		uintptr(unsafe.Pointer(&iosb)), 0, 0, uintptr(share), 1, uintptr(opts), 0, 0); int32(st) < 0 {
		return 0, fmt.Errorf("NtCreateFile(%q) failed: NTSTATUS 0x%08x", name, uint32(st))
	}
	return h, nil
}

func openLocalRegularFile(p string) (*os.File, error) { return openLocalRegularFileObserved(p, nil) }

// openLocalRegularFileObserved verifies local drive identity (GetDriveTypeW + strict
// QueryDosDeviceW) and opens the leaf via NtCreateFile handle-relative traversal
// from \??\X:\ with FILE_OPEN_REPARSE_POINT at every component, eliminating ancestor TOCTOU.
func openLocalRegularFileObserved(p string, obs func(syscall.Handle, string, bool)) (*os.File, error) {
	if p == "" || !filepath.IsAbs(p) || strings.HasPrefix(p, `\\`) {
		return nil, fmt.Errorf("%w: unsafe or non-absolute path %q", ErrInvalidCandidate, p)
	}
	clean := filepath.Clean(p)
	if len(clean) < 4 || !((clean[0] >= 'A' && clean[0] <= 'Z') || (clean[0] >= 'a' && clean[0] <= 'z')) || clean[1] != ':' || clean[2] != '\\' {
		return nil, fmt.Errorf("%w: path %q must use a local drive letter", ErrInvalidCandidate, clean)
	}
	driveRoot := strings.ToUpper(clean[:3])
	if err := verifyLocalDriveRoot(driveRoot); err != nil {
		return nil, err
	}
	driveNameU16, err := syscall.UTF16PtrFromString(driveRoot[:2])
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidCandidate, err)
	}
	dosBuf := make([]uint16, 512)
	nDos, _, callErr := procQueryDosDeviceW.Call(uintptr(unsafe.Pointer(driveNameU16)), uintptr(unsafe.Pointer(&dosBuf[0])), uintptr(len(dosBuf)))
	if nDos == 0 {
		return nil, fmt.Errorf("%w: QueryDosDeviceW(%s) failed: %v", ErrInvalidCandidate, driveRoot[:2], callErr)
	}
	dosTarget := strings.ToUpper(syscall.UTF16ToString(dosBuf[:nDos]))
	for _, pfx := range []string{`\DEVICE\MUP`, `\DEVICE\LANMANREDIRECTOR`, `\DEVICE\WEBDAVREDIRECTOR`, `\??\UNC\`} {
		if strings.HasPrefix(dosTarget, pfx) {
			return nil, fmt.Errorf("%w: refusing network-backed drive %q -> %q", ErrInvalidCandidate, driveRoot, dosTarget)
		}
	}

	parts := strings.Split(strings.TrimPrefix(clean, clean[:3]), `\`)
	if len(parts) == 0 || parts[len(parts)-1] == "" {
		return nil, fmt.Errorf("%w: empty leaf in %q", ErrInvalidCandidate, clean)
	}
	curDir, err := ntOpenRelative(0, `\??\`+driveRoot, true, obs)
	if err != nil {
		return nil, fmt.Errorf("%w: open volume root %q: %v", ErrInvalidCandidate, driveRoot, err)
	}
	defer func() {
		if curDir != 0 {
			_ = syscall.CloseHandle(curDir)
		}
	}()
	for _, part := range parts[:len(parts)-1] {
		if part == "" || part == "." || part == ".." {
			return nil, fmt.Errorf("%w: invalid path segment %q in %q", ErrInvalidCandidate, part, clean)
		}
		nextDir, err := ntOpenRelative(curDir, part, true, obs)
		if err != nil {
			return nil, fmt.Errorf("%w: open ancestor %q: %v", ErrInvalidCandidate, part, err)
		}
		_ = syscall.CloseHandle(curDir)
		curDir = nextDir
		var info syscall.ByHandleFileInformation
		if err := syscall.GetFileInformationByHandle(curDir, &info); err != nil ||
			info.FileAttributes&winFileAttrReparse != 0 || info.FileAttributes&winFileAttrDir == 0 {
			return nil, fmt.Errorf("%w: refusing reparse point or non-directory ancestor %q", ErrInvalidCandidate, part)
		}
	}
	h, err := ntOpenRelative(curDir, parts[len(parts)-1], false, obs)
	if err != nil {
		return nil, fmt.Errorf("%w: open %q: %v", ErrInvalidCandidate, clean, err)
	}
	_ = syscall.CloseHandle(curDir)
	curDir = 0
	closeOnErr := true
	defer func() {
		if closeOnErr {
			_ = syscall.CloseHandle(h)
		}
	}()
	if err := inspectRegularDiskHandle(h, clean); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidCandidate, err)
	}
	buf := make([]uint16, 1024)
	n, _, callErr := procGetFinalPathNameByHdlW.Call(uintptr(h), uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)), 0)
	if n == 0 || int(n) >= len(buf) {
		return nil, fmt.Errorf("%w: resolve final path for %q: %v", ErrInvalidCandidate, clean, callErr)
	}
	finalPath := syscall.UTF16ToString(buf[:n])
	if !strings.HasPrefix(finalPath, `\\?\`) || strings.HasPrefix(strings.ToUpper(finalPath), `\\?\UNC\`) || len(finalPath) < 7 || finalPath[5] != ':' || finalPath[6] != '\\' {
		return nil, fmt.Errorf("%w: refusing non-local path %q", ErrInvalidCandidate, finalPath)
	}
	if err := verifyLocalDriveRoot(finalPath[4:7]); err != nil {
		return nil, err
	}
	closeOnErr = false
	return os.NewFile(uintptr(h), clean), nil
}

func hasUnsafeArgChars(s string) bool { return s == "" || strings.ContainsAny(s, "\"\r\n\x00") }

// ElevateMachineApplyWindows launches the protected root zan-updater.exe with UAC ("runas")
// and CWD set to workDir (installRoot, outside Application\).
func ElevateMachineApplyWindows(protectedUpdaterExe, workDir, envelopePath, installerPath string) (int, error) {
	if hasUnsafeArgChars(protectedUpdaterExe) || hasUnsafeArgChars(workDir) || hasUnsafeArgChars(envelopePath) || hasUnsafeArgChars(installerPath) {
		return 1, fmt.Errorf("%w: unsafe characters in elevation arguments", ErrInvalidCandidate)
	}
	f, err := openLocalRegularFile(protectedUpdaterExe)
	if err != nil {
		return 1, fmt.Errorf("protected updater: %w", err)
	}
	_ = f.Close()
	verb, _ := syscall.UTF16PtrFromString("runas")
	file, _ := syscall.UTF16PtrFromString(protectedUpdaterExe)
	params, _ := syscall.UTF16PtrFromString(fmt.Sprintf(`machine-apply --envelope "%s" --installer "%s"`, envelopePath, installerPath))
	dir, _ := syscall.UTF16PtrFromString(workDir)
	sei := shellExecuteInfoW{cbSize: uint32(unsafe.Sizeof(shellExecuteInfoW{})), fMask: 0x00000140, lpVerb: verb, lpFile: file, lpParameters: params, lpDirectory: dir}
	if ok, _, callErr := procShellExecuteExW.Call(uintptr(unsafe.Pointer(&sei))); ok == 0 {
		if errno, ok := callErr.(syscall.Errno); ok && uint32(errno) == 1223 {
			return 1223, ErrUACCancelled
		}
		return 1, fmt.Errorf("ShellExecuteExW(runas) failed: %w", callErr)
	}
	if sei.hProcess == 0 {
		return 1, errors.New("ShellExecuteExW(runas) returned empty process handle")
	}
	defer procCloseHandleWin.Call(sei.hProcess)
	_, _, _ = procWaitForSingle.Call(sei.hProcess, 0xFFFFFFFF)
	var code uint32
	if got, _, _ := procGetExitCode.Call(sei.hProcess, uintptr(unsafe.Pointer(&code))); got == 0 {
		return 1, errors.New("GetExitCodeProcess failed after elevated machine-apply")
	}
	return int(code), nil
}

// ExecSetupProcess runs the verified private Setup copy with fixed controlled args
// and working directory set inside the admin-private directory (outside Application\).
func ExecSetupProcess(exePath string, args []string) (int, error) {
	cmd := exec.Command(exePath, args...)
	cmd.Dir = filepath.Dir(exePath)
	if err := cmd.Run(); err != nil {
		var exitErr *exec.ExitError
		if errors.As(err, &exitErr) {
			return exitErr.ExitCode(), nil
		}
		return 1, err
	}
	return 0, nil
}
