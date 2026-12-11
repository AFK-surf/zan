//go:build windows

package platform

import (
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"unsafe"
)

const (
	winFileAttributeReparsePoint = 0x0400
	winFileAttributeDirectory    = 0x0010
	winFileFlagOpenReparsePoint  = 0x00200000
	winFileFlagBackupSemantics   = 0x02000000
	winReadControl               = 0x00020000
	winFileTypeDisk              = 1
	winDriveNoRootDir            = 1
	winDriveRemote               = 4
	winAllowedNonAdminRXMask     = 0xA01200A9 // GENERIC_READ|GENERIC_EXECUTE|SYNCHRONIZE|READ_CONTROL|FILE_READ_*|FILE_EXECUTE
	winSeeMaskNoCloseProcess     = 0x00000040
	winSeeMaskNoAsync            = 0x00000100
	winSWHide                    = 0
	winErrorCancelled            = 1223
	winErrorAlreadyExists        = 183
	winInfinite                  = 0xFFFFFFFF
	winSeFileObject              = 1
	winOwnerAndDaclInfo          = 5 // OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION
	winAclSizeInformation        = 2
	winSddlRevision1             = 1
	winTrustedInstallerSID       = "S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464"
	winAdminOnlySDDL             = "O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
)

type winGUID struct {
	Data1 uint32
	Data2 uint16
	Data3 uint16
	Data4 [8]byte
}

type winSecurityAttributes struct {
	nLength              uint32
	lpSecurityDescriptor uintptr
	bInheritHandle       uint32
}

type winAclSizeInfo struct{ AceCount, AclBytesInUse, AclBytesFree uint32 }
type winAceHeader struct {
	AceType, AceFlags uint8
	AceSize           uint16
}

type winAccessAllowedAce struct {
	Header   winAceHeader
	Mask     uint32
	SidStart uint32
}

type shellExecuteInfoW struct {
	cbSize, fMask                                   uint32
	hwnd                                            uintptr
	lpVerb, lpFile, lpParameters, lpDirectory       *uint16
	nShow                                           int32
	hInstApp, lpIDList                              uintptr
	lpClass                                         *uint16
	hkeyClass                                       uintptr
	dwHotKey                                        uint32
	hIconOrMonitor, hProcess                        uintptr
}

var (
	folderIDProgramFilesX64 = winGUID{0x6D809377, 0x6AF0, 0x444B, [8]byte{0x89, 0x57, 0xA3, 0x77, 0x3F, 0x02, 0x20, 0x0E}}
	folderIDProgramData     = winGUID{0x62AB5D82, 0xFDC1, 0x4DC3, [8]byte{0xA9, 0xDD, 0x07, 0x0D, 0x1D, 0x49, 0x5D, 0x97}}

	modShell32Machine          = syscall.NewLazyDLL("shell32.dll")
	modOle32Machine            = syscall.NewLazyDLL("ole32.dll")
	modAdvapi32Machine         = syscall.NewLazyDLL("advapi32.dll")
	procIsUserAnAdmin          = modShell32Machine.NewProc("IsUserAnAdmin")
	procSHGetKnownFolderPath   = modShell32Machine.NewProc("SHGetKnownFolderPath")
	procShellExecuteExW        = modShell32Machine.NewProc("ShellExecuteExW")
	procCoTaskMemFree          = modOle32Machine.NewProc("CoTaskMemFree")
	procCreateDirectoryW       = modKernel32Win.NewProc("CreateDirectoryW")
	procCreateMutexW           = modKernel32Win.NewProc("CreateMutexW")
	procReleaseMutex           = modKernel32Win.NewProc("ReleaseMutex")
	procGetFileType            = modKernel32Win.NewProc("GetFileType")
	procGetDriveTypeW          = modKernel32Win.NewProc("GetDriveTypeW")
	procGetFinalPathNameByHdlW = modKernel32Win.NewProc("GetFinalPathNameByHandleW")
	procLocalFree              = modKernel32Win.NewProc("LocalFree")
	procConvertStringSDToSDW   = modAdvapi32Machine.NewProc("ConvertStringSecurityDescriptorToSecurityDescriptorW")
	procGetSecurityInfo        = modAdvapi32Machine.NewProc("GetSecurityInfo")
	procGetAclInformation      = modAdvapi32Machine.NewProc("GetAclInformation")
	procGetAce                 = modAdvapi32Machine.NewProc("GetAce")
	procConvertSidToStringSidW = modAdvapi32Machine.NewProc("ConvertSidToStringSidW")
)

// IsCurrentProcessAdmin reports whether the current process token has Administrator privileges.
func IsCurrentProcessAdmin() bool {
	r, _, _ := procIsUserAnAdmin.Call()
	return r != 0
}

func knownFolderPath(id *winGUID) (string, error) {
	var p *uint16
	hr, _, _ := procSHGetKnownFolderPath.Call(uintptr(unsafe.Pointer(id)), 0, 0, uintptr(unsafe.Pointer(&p)))
	if hr != 0 || p == nil {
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
			break
		}
		u16 = append(u16, ch)
	}
	return syscall.UTF16ToString(u16)
}

func KnownProgramFilesX64() (string, error) { return knownFolderPath(&folderIDProgramFilesX64) }
func KnownProgramData() (string, error)     { return knownFolderPath(&folderIDProgramData) }

// AcquireMachineUpdateLock acquires the machine-wide kernel mutex serializing machine-apply.
func AcquireMachineUpdateLock() (func(), error) {
	name, err := syscall.UTF16PtrFromString(`Global\ZanMachineUpdaterLock`)
	if err != nil {
		return nil, err
	}
	h, _, callErr := procCreateMutexW.Call(0, 1, uintptr(unsafe.Pointer(name)))
	if h == 0 {
		return nil, fmt.Errorf("CreateMutexW failed: %w", callErr)
	}
	if errno, ok := callErr.(syscall.Errno); ok && uint32(errno) == winErrorAlreadyExists {
		procCloseHandleWin.Call(h)
		return nil, ErrMachineUpdateBusy
	}
	return func() { procReleaseMutex.Call(h); procCloseHandleWin.Call(h) }, nil
}

func sidToString(pSid uintptr) (string, error) {
	var pStr *uint16
	ok, _, err := procConvertSidToStringSidW.Call(pSid, uintptr(unsafe.Pointer(&pStr)))
	if ok == 0 || pStr == nil {
		return "", fmt.Errorf("ConvertSidToStringSidW failed: %w", err)
	}
	defer procLocalFree.Call(uintptr(unsafe.Pointer(pStr)))
	return utf16PtrToString(pStr), nil
}

func isAdminSID(sid string) bool {
	return sid == "S-1-5-18" || sid == "S-1-5-32-544" || sid == winTrustedInstallerSID
}

func openDirHandleNoFollow(dir string) (syscall.Handle, error) {
	u16, err := syscall.UTF16PtrFromString(dir)
	if err != nil {
		return 0, err
	}
	h, err := syscall.CreateFile(u16, winReadControl,
		syscall.FILE_SHARE_READ|syscall.FILE_SHARE_WRITE|syscall.FILE_SHARE_DELETE,
		nil, syscall.OPEN_EXISTING, winFileFlagOpenReparsePoint|winFileFlagBackupSemantics, 0)
	if err != nil {
		return 0, fmt.Errorf("open directory %q: %w", dir, err)
	}
	var info syscall.ByHandleFileInformation
	if err := syscall.GetFileInformationByHandle(h, &info); err != nil {
		_ = syscall.CloseHandle(h)
		return 0, fmt.Errorf("GetFileInformationByHandle(%q): %w", dir, err)
	}
	if info.FileAttributes&winFileAttributeReparsePoint != 0 {
		_ = syscall.CloseHandle(h)
		return 0, fmt.Errorf("refusing reparse point %q", dir)
	}
	if info.FileAttributes&winFileAttributeDirectory == 0 {
		_ = syscall.CloseHandle(h)
		return 0, fmt.Errorf("expected directory at %q", dir)
	}
	return h, nil
}

// verifyAdminOnlyDir inspects an existing directory via an opened, non-reparse
// directory handle (GetSecurityInfo) to eliminate name-to-handle TOCTOU.
func verifyAdminOnlyDir(dir string, allowNonAdminRX bool) error {
	h, err := openDirHandleNoFollow(dir)
	if err != nil {
		return err
	}
	defer syscall.CloseHandle(h)

	var pOwner, pDacl, pSD uintptr
	rc, _, _ := procGetSecurityInfo.Call(uintptr(h), winSeFileObject, winOwnerAndDaclInfo,
		uintptr(unsafe.Pointer(&pOwner)), 0, uintptr(unsafe.Pointer(&pDacl)), 0, uintptr(unsafe.Pointer(&pSD)))
	if rc != 0 {
		return fmt.Errorf("GetSecurityInfo(%s) failed: %d", dir, rc)
	}
	defer procLocalFree.Call(pSD)
	if pOwner == 0 || pDacl == 0 {
		return fmt.Errorf("refusing directory %q with NULL owner or NULL DACL", dir)
	}
	ownerSID, err := sidToString(pOwner)
	if err != nil || !isAdminSID(ownerSID) {
		return fmt.Errorf("refusing directory %q with non-admin owner %q", dir, ownerSID)
	}
	var aclInfo winAclSizeInfo
	if ok, _, err := procGetAclInformation.Call(pDacl, uintptr(unsafe.Pointer(&aclInfo)), uintptr(unsafe.Sizeof(aclInfo)), winAclSizeInformation); ok == 0 {
		return fmt.Errorf("GetAclInformation(%s) failed: %w", dir, err)
	}
	for i := uint32(0); i < aclInfo.AceCount; i++ {
		var pAce *winAccessAllowedAce
		if ok, _, err := procGetAce.Call(pDacl, uintptr(i), uintptr(unsafe.Pointer(&pAce))); ok == 0 || pAce == nil {
			return fmt.Errorf("GetAce(%s, %d) failed: %w", dir, i, err)
		}
		if pAce.Header.AceType == 1 {
			continue // ACCESS_DENIED_ACE_TYPE restricts access only
		}
		if pAce.Header.AceType != 0 {
			return fmt.Errorf("refusing directory %q with unsupported ACE type %d", dir, pAce.Header.AceType)
		}
		sid, err := sidToString(uintptr(unsafe.Pointer(&pAce.SidStart)))
		if err != nil {
			return fmt.Errorf("refusing directory %q with unreadable ACE SID: %w", dir, err)
		}
		if isAdminSID(sid) {
			continue
		}
		if !allowNonAdminRX || (pAce.Mask&^uint32(winAllowedNonAdminRXMask)) != 0 {
			return fmt.Errorf("refusing directory %q granting access (0x%08x) to non-admin SID %q", dir, pAce.Mask, sid)
		}
	}
	return nil
}

func createAdminOnlyDirAtomic(dir string, allowNonAdminRX bool) error {
	sddl, err := syscall.UTF16PtrFromString(winAdminOnlySDDL)
	if err != nil {
		return err
	}
	var pSD uintptr
	if ok, _, err := procConvertStringSDToSDW.Call(uintptr(unsafe.Pointer(sddl)), winSddlRevision1, uintptr(unsafe.Pointer(&pSD)), 0); ok == 0 || pSD == 0 {
		return fmt.Errorf("ConvertStringSecurityDescriptorToSecurityDescriptorW failed: %w", err)
	}
	defer procLocalFree.Call(pSD)

	sa := winSecurityAttributes{nLength: uint32(unsafe.Sizeof(winSecurityAttributes{})), lpSecurityDescriptor: pSD}
	dirU16, err := syscall.UTF16PtrFromString(dir)
	if err != nil {
		return err
	}
	created, _, callErr := procCreateDirectoryW.Call(uintptr(unsafe.Pointer(dirU16)), uintptr(unsafe.Pointer(&sa)))
	if created != 0 {
		return verifyAdminOnlyDir(dir, allowNonAdminRX)
	}
	if errno, isErrno := callErr.(syscall.Errno); isErrno && uint32(errno) == winErrorAlreadyExists {
		return verifyAdminOnlyDir(dir, allowNonAdminRX)
	}
	return fmt.Errorf("CreateDirectoryW(%s) failed: %w", dir, callErr)
}

// EnsureAdminUpdaterDataDir verifies parentRoot is not a reparse point, then creates
// or verifies zanDir and updaterDir via handle-bound Win32 security checks.
func EnsureAdminUpdaterDataDir(parentRoot, zanDir, updaterDir string) error {
	if !IsCurrentProcessAdmin() {
		return ErrNotElevated
	}
	ph, err := openDirHandleNoFollow(parentRoot)
	if err != nil {
		return fmt.Errorf("unsafe parent directory %q: %w", parentRoot, err)
	}
	_ = syscall.CloseHandle(ph)
	if err := createAdminOnlyDirAtomic(zanDir, true); err != nil {
		return err
	}
	return createAdminOnlyDirAtomic(updaterDir, false)
}

// CreateAdminPrivateDir creates a fresh random subdirectory inside a verified admin-only baseDir.
func CreateAdminPrivateDir(baseDir string) (string, error) {
	if !IsCurrentProcessAdmin() {
		return "", ErrNotElevated
	}
	if err := verifyAdminOnlyDir(baseDir, false); err != nil {
		return "", err
	}
	var rnd [12]byte
	if _, err := rand.Read(rnd[:]); err != nil {
		return "", err
	}
	dir := filepath.Join(baseDir, "apply-"+hex.EncodeToString(rnd[:]))
	if err := createAdminOnlyDirAtomic(dir, false); err != nil {
		return "", err
	}
	return dir, nil
}

// openLocalRegularFile opens a local-disk regular file without following reparse points
// and validates the opened handle (disk type, non-reparse, non-dir, local non-remote drive).
func openLocalRegularFile(p string) (*os.File, error) {
	if p == "" || !filepath.IsAbs(p) {
		return nil, fmt.Errorf("%w: path must be absolute", ErrInvalidCandidate)
	}
	if strings.HasPrefix(p, `\\`) {
		return nil, fmt.Errorf("%w: refusing UNC or device path %q", ErrInvalidCandidate, p)
	}
	clean := filepath.Clean(p)
	u16, err := syscall.UTF16PtrFromString(clean)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidCandidate, err)
	}
	h, err := syscall.CreateFile(u16, syscall.GENERIC_READ, syscall.FILE_SHARE_READ,
		nil, syscall.OPEN_EXISTING, syscall.FILE_ATTRIBUTE_NORMAL|winFileFlagOpenReparsePoint, 0)
	if err != nil {
		return nil, fmt.Errorf("%w: open %q: %v", ErrInvalidCandidate, clean, err)
	}
	closeOnErr := true
	defer func() {
		if closeOnErr {
			_ = syscall.CloseHandle(h)
		}
	}()
	if ft, _, _ := procGetFileType.Call(uintptr(h)); uint32(ft) != winFileTypeDisk {
		return nil, fmt.Errorf("%w: %q is not a local disk file (type=%d)", ErrInvalidCandidate, clean, uint32(ft))
	}
	var info syscall.ByHandleFileInformation
	if err := syscall.GetFileInformationByHandle(h, &info); err != nil {
		return nil, fmt.Errorf("%w: inspect handle %q: %v", ErrInvalidCandidate, clean, err)
	}
	if info.FileAttributes&winFileAttributeReparsePoint != 0 {
		return nil, fmt.Errorf("%w: refusing reparse point %q", ErrInvalidCandidate, clean)
	}
	if info.FileAttributes&winFileAttributeDirectory != 0 {
		return nil, fmt.Errorf("%w: %q is a directory", ErrInvalidCandidate, clean)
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
	driveRootU16, err := syscall.UTF16PtrFromString(finalPath[4:7])
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidCandidate, err)
	}
	if dt, _, _ := procGetDriveTypeW.Call(uintptr(unsafe.Pointer(driveRootU16))); uint32(dt) <= winDriveNoRootDir || uint32(dt) == winDriveRemote {
		return nil, fmt.Errorf("%w: refusing remote or unknown drive for %q (type=%d)", ErrInvalidCandidate, finalPath, uint32(dt))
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
	verb, err := syscall.UTF16PtrFromString("runas")
	if err != nil {
		return 1, err
	}
	file, err := syscall.UTF16PtrFromString(protectedUpdaterExe)
	if err != nil {
		return 1, err
	}
	params, err := syscall.UTF16PtrFromString(fmt.Sprintf(`machine-apply --envelope "%s" --installer "%s"`, envelopePath, installerPath))
	if err != nil {
		return 1, err
	}
	dir, err := syscall.UTF16PtrFromString(workDir)
	if err != nil {
		return 1, err
	}
	sei := shellExecuteInfoW{
		cbSize:       uint32(unsafe.Sizeof(shellExecuteInfoW{})),
		fMask:        winSeeMaskNoCloseProcess | winSeeMaskNoAsync,
		lpVerb:       verb,
		lpFile:       file,
		lpParameters: params,
		lpDirectory:  dir,
		nShow:        winSWHide,
	}
	if ok, _, callErr := procShellExecuteExW.Call(uintptr(unsafe.Pointer(&sei))); ok == 0 {
		if errno, isErrno := callErr.(syscall.Errno); isErrno && uint32(errno) == winErrorCancelled {
			return winErrorCancelled, ErrUACCancelled
		}
		return 1, fmt.Errorf("ShellExecuteExW(runas) failed: %w", callErr)
	}
	if sei.hProcess == 0 {
		return 1, errors.New("ShellExecuteExW(runas) returned empty process handle")
	}
	defer procCloseHandleWin.Call(sei.hProcess)
	_, _, _ = procWaitForSingle.Call(sei.hProcess, winInfinite)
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
