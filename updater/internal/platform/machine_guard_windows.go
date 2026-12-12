//go:build windows

package platform

import (
	"errors"
	"fmt"
	"syscall"
	"unsafe"
)

// The two ways a path under %ProgramFiles%\Zan can fail the machine installer's
// checks, kept apart because zan-installer.nsi gives them different exit codes:
// a reparse point, a file where a directory belongs, or attributes that cannot
// be read (12); an owner or DACL a standard user could abuse (13).
var (
	ErrMachinePathReparse = errors.New("reparse point, wrong object type, or unreadable attributes")
	ErrMachinePathUnsafe  = errors.New("unsafe owner or DACL")
)

const winCreatorOwnerSID = "S-1-3-0"

var (
	folderIDCommonPrograms = winGUID{0x0139D44E, 0x6AFE, 0x49F2, [8]byte{0x86, 0x90, 0x3D, 0xAF, 0xCA, 0xE6, 0xFF, 0xB8}}
	folderIDPublicDesktop  = winGUID{0xC4AA340D, 0xF20F, 0x4863, [8]byte{0xAF, 0xEF, 0xF8, 0x7E, 0xF2, 0xE6, 0xBA, 0x25}}
)

func KnownCommonPrograms() (string, error) { return knownFolderPath(&folderIDCommonPrograms) }
func KnownPublicDesktop() (string, error)  { return knownFolderPath(&folderIDPublicDesktop) }

// InspectMachineInstallPath is zan-installer.nsi's AssertNotReparseDir (wantDir)
// or AssertSafeExistingObject, each followed by AssertSafeDirACL, on one handle
// opened without following reparse points. An absent path is not an error.
func InspectMachineInstallPath(path string, wantDir bool) (exists bool, err error) {
	u16, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return false, fmt.Errorf("%w: %s: %v", ErrMachinePathReparse, path, err)
	}
	h, err := syscall.CreateFile(u16, winReadControl,
		syscall.FILE_SHARE_READ|syscall.FILE_SHARE_WRITE|syscall.FILE_SHARE_DELETE,
		nil, syscall.OPEN_EXISTING, winFlagOpenReparse|winFlagBackupSemantics, 0)
	if err != nil {
		switch err {
		case syscall.ERROR_FILE_NOT_FOUND, syscall.ERROR_PATH_NOT_FOUND:
			return false, nil
		case syscall.ERROR_ACCESS_DENIED:
			return true, fmt.Errorf("%w: cannot read the security descriptor of %s", ErrMachinePathUnsafe, path)
		}
		return false, fmt.Errorf("%w: %s: %v", ErrMachinePathReparse, path, err)
	}
	defer syscall.CloseHandle(h)
	var info syscall.ByHandleFileInformation
	if err := syscall.GetFileInformationByHandle(h, &info); err != nil {
		return true, fmt.Errorf("%w: %s: %v", ErrMachinePathReparse, path, err)
	}
	if info.FileAttributes&winFileAttrReparse != 0 {
		return true, fmt.Errorf("%w: %s is a reparse point", ErrMachinePathReparse, path)
	}
	if wantDir && info.FileAttributes&winFileAttrDir == 0 {
		return true, fmt.Errorf("%w: expected a directory at %s", ErrMachinePathReparse, path)
	}
	return true, verifyMachineTreeSecurity(h, path)
}

// verifyMachineTreeSecurity is AssertSafeDirACL: an administrator, SYSTEM or
// TrustedInstaller owner; only allow and deny ACEs; CREATOR OWNER only when
// inherit-only; every other non-admin allow ACE within read/execute.
func verifyMachineTreeSecurity(h syscall.Handle, label string) error {
	var pOwner, pDacl, pSD uintptr
	if rc, _, _ := procGetSecurityInfo.Call(uintptr(h), 1, 5, uintptr(unsafe.Pointer(&pOwner)), 0, uintptr(unsafe.Pointer(&pDacl)), 0, uintptr(unsafe.Pointer(&pSD))); rc != 0 {
		return fmt.Errorf("%w: GetSecurityInfo(%s) failed: %d", ErrMachinePathUnsafe, label, rc)
	}
	defer procLocalFree.Call(pSD)
	if pOwner == 0 || pDacl == 0 {
		return fmt.Errorf("%w: %s has a NULL owner or NULL DACL", ErrMachinePathUnsafe, label)
	}
	if owner, err := sidToString(pOwner); err != nil || !isAdminSID(owner) {
		return fmt.Errorf("%w: %s is owned by %q", ErrMachinePathUnsafe, label, owner)
	}
	var aclInfo winAclSizeInfo
	if ok, _, err := procGetAclInformation.Call(pDacl, uintptr(unsafe.Pointer(&aclInfo)), uintptr(unsafe.Sizeof(aclInfo)), 2); ok == 0 {
		return fmt.Errorf("%w: GetAclInformation(%s): %v", ErrMachinePathUnsafe, label, err)
	}
	for i := uint32(0); i < aclInfo.AceCount; i++ {
		var pAce *winAccessAllowedAce
		if ok, _, err := procGetAce.Call(pDacl, uintptr(i), uintptr(unsafe.Pointer(&pAce))); ok == 0 || pAce == nil {
			return fmt.Errorf("%w: GetAce(%s, %d): %v", ErrMachinePathUnsafe, label, i, err)
		}
		switch pAce.Header.AceType {
		case 1:
			continue
		case 0:
		default:
			return fmt.Errorf("%w: %s has an ACE of type %d", ErrMachinePathUnsafe, label, pAce.Header.AceType)
		}
		sid, err := sidToString(uintptr(unsafe.Pointer(&pAce.SidStart)))
		if err != nil {
			return fmt.Errorf("%w: %s has an unreadable ACE SID: %v", ErrMachinePathUnsafe, label, err)
		}
		switch {
		case isAdminSID(sid):
		case sid == winCreatorOwnerSID:
			if pAce.Header.AceFlags&winInheritOnlyAce == 0 {
				return fmt.Errorf("%w: %s grants CREATOR OWNER effective access", ErrMachinePathUnsafe, label)
			}
		case pAce.Mask&^winAllowedNonAdminRXMask != 0:
			return fmt.Errorf("%w: %s grants 0x%08x to %s", ErrMachinePathUnsafe, label, pAce.Mask, sid)
		}
	}
	return nil
}

// RunElevated starts exe through UAC ("runas") with params and working
// directory dir, waits for it and returns its exit code; a declined prompt is
// ErrUACCancelled with code 1223.
func RunElevated(exe, params, dir string) (int, error) {
	verb, _ := syscall.UTF16PtrFromString("runas")
	file, err := syscall.UTF16PtrFromString(exe)
	if err != nil {
		return 1, err
	}
	par, err := syscall.UTF16PtrFromString(params)
	if err != nil {
		return 1, err
	}
	wd, err := syscall.UTF16PtrFromString(dir)
	if err != nil {
		return 1, err
	}
	sei := shellExecuteInfoW{cbSize: uint32(unsafe.Sizeof(shellExecuteInfoW{})), fMask: 0x00000140, lpVerb: verb, lpFile: file, lpParameters: par, lpDirectory: wd}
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
		return 1, errors.New("GetExitCodeProcess failed after elevated run")
	}
	return int(code), nil
}
