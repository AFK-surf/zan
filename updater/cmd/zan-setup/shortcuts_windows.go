//go:build windows

package main

import (
	"errors"
	"fmt"
	"path/filepath"
	"runtime"
	"syscall"
	"unsafe"
)

type winGUID struct {
	Data1 uint32
	Data2 uint16
	Data3 uint16
	Data4 [8]byte
}

const (
	coinitApartmentThreaded = 0x2
	coinitDisableOLE1DDE    = 0x4
	clsctxInprocServer      = 0x1
	rpcEChangedMode         = int32(-2147417850) // 0x80010106
	swShowNormal            = 1
	vtLPWSTR                = 31
)

type propertyKey struct {
	fmtid winGUID
	pid   uint32
}

type propVariant struct {
	vt         uint16
	wReserved1 uint16
	wReserved2 uint16
	wReserved3 uint16
	val        unsafe.Pointer
	pad        uintptr
}

var (
	// CLSID_ShellLink {00021401-0000-0000-C000-000000000046}
	clsidShellLink = winGUID{
		Data1: 0x00021401,
		Data2: 0x0000,
		Data3: 0x0000,
		Data4: [8]byte{0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46},
	}
	// IID_IShellLinkW {000214F9-0000-0000-C000-000000000046}
	iidIShellLinkW = winGUID{
		Data1: 0x000214F9,
		Data2: 0x0000,
		Data3: 0x0000,
		Data4: [8]byte{0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46},
	}
	// IID_IPersistFile {0000010B-0000-0000-C000-000000000046}
	iidIPersistFile = winGUID{
		Data1: 0x0000010B,
		Data2: 0x0000,
		Data3: 0x0000,
		Data4: [8]byte{0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46},
	}
	// IID_IPropertyStore {886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99}
	iidIPropertyStore = winGUID{
		Data1: 0x886D8EEB,
		Data2: 0x8CF2,
		Data3: 0x4446,
		Data4: [8]byte{0x8D, 0x02, 0xCD, 0xBA, 0x1D, 0xBD, 0xCF, 0x99},
	}
	// PKEY_AppUserModel_ID {9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3}, 5
	pkeyAppUserModelID = propertyKey{
		fmtid: winGUID{
			Data1: 0x9F4C2855,
			Data2: 0x9F79,
			Data3: 0x4B39,
			Data4: [8]byte{0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3},
		},
		pid: 5,
	}

	ole32                = syscall.NewLazyDLL("ole32.dll")
	procCoInitializeEx   = ole32.NewProc("CoInitializeEx")
	procCoUninitialize   = ole32.NewProc("CoUninitialize")
	procCoCreateInstance = ole32.NewProc("CoCreateInstance")
	procPropVariantClear = ole32.NewProc("PropVariantClear")

	procShellExecuteW = shell32.NewProc("ShellExecuteW")
)

type iShellLinkWVtbl struct {
	QueryInterface      uintptr // 0
	AddRef              uintptr // 1
	Release             uintptr // 2
	GetPath             uintptr // 3
	GetIDList           uintptr // 4
	SetIDList           uintptr // 5
	GetDescription      uintptr // 6
	SetDescription      uintptr // 7
	GetWorkingDirectory uintptr // 8
	SetWorkingDirectory uintptr // 9
	GetArguments        uintptr // 10
	SetArguments        uintptr // 11
	GetHotkey           uintptr // 12
	SetHotkey           uintptr // 13
	GetShowCmd          uintptr // 14
	SetShowCmd          uintptr // 15
	GetIconLocation     uintptr // 16
	SetIconLocation     uintptr // 17
	SetRelativePath     uintptr // 18
	Resolve             uintptr // 19
	SetPath             uintptr // 20
}

type iShellLinkW struct {
	vtbl *iShellLinkWVtbl
}

type iPersistFileVtbl struct {
	QueryInterface uintptr // 0
	AddRef         uintptr // 1
	Release        uintptr // 2
	GetClassID     uintptr // 3
	IsDirty        uintptr // 4
	Load           uintptr // 5
	Save           uintptr // 6
	SaveCompleted  uintptr // 7
	GetCurFile     uintptr // 8
}

type iPersistFile struct {
	vtbl *iPersistFileVtbl
}

type iPropertyStoreVtbl struct {
	QueryInterface uintptr // 0
	AddRef         uintptr // 1
	Release        uintptr // 2
	GetCount       uintptr // 3
	GetAt          uintptr // 4
	GetValue       uintptr // 5
	SetValue       uintptr // 6
	Commit         uintptr // 7
}

type iPropertyStore struct {
	vtbl *iPropertyStoreVtbl
}

func hrFailed(r1 uintptr) bool {
	return int32(r1) < 0
}

func formatHR(op string, r1 uintptr) error {
	return fmt.Errorf("%s failed: HRESULT 0x%08x", op, uint32(r1))
}

// runWithCOMOnCurrentThread initializes STA COM on the caller's OS thread
// (which must already be locked via runtime.LockOSThread). If COM is already
// initialized in MTA mode (RPC_E_CHANGED_MODE), fn runs without calling
// CoUninitialize so foreign apartment state is preserved.
func runWithCOMOnCurrentThread(fn func() error) error {
	r1, _, _ := procCoInitializeEx.Call(0, coinitApartmentThreaded|coinitDisableOLE1DDE)
	hr := int32(r1)
	switch {
	case hr >= 0:
		defer procCoUninitialize.Call()
	case hr == rpcEChangedMode:
		// Already initialized in MTA on this OS thread; CLSID_ShellLink
		// marshals via host STA, and we must not uninitialize foreign COM.
	default:
		return formatHR("CoInitializeEx", r1)
	}
	return fn()
}

// withCOMApartment executes fn on a dedicated OS-locked thread with STA COM
// initialized.
func withCOMApartment(fn func() error) error {
	done := make(chan error, 1)
	go func() {
		runtime.LockOSThread()
		defer runtime.UnlockOSThread()
		done <- runWithCOMOnCurrentThread(fn)
	}()
	return <-done
}

func (sl *iShellLinkW) release() {
	if sl != nil && sl.vtbl != nil {
		_, _, _ = syscall.SyscallN(sl.vtbl.Release, uintptr(unsafe.Pointer(sl)))
	}
}

func (pf *iPersistFile) release() {
	if pf != nil && pf.vtbl != nil {
		_, _, _ = syscall.SyscallN(pf.vtbl.Release, uintptr(unsafe.Pointer(pf)))
	}
}

func (ps *iPropertyStore) release() {
	if ps != nil && ps.vtbl != nil {
		_, _, _ = syscall.SyscallN(ps.vtbl.Release, uintptr(unsafe.Pointer(ps)))
	}
}

func (sl *iShellLinkW) setPath(target string) error {
	ptr, err := syscall.UTF16PtrFromString(target)
	if err != nil {
		return fmt.Errorf("shortcut target %q: %w", target, err)
	}
	r1, _, _ := syscall.SyscallN(sl.vtbl.SetPath, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(ptr)))
	if hrFailed(r1) {
		return formatHR("IShellLinkW.SetPath", r1)
	}
	return nil
}

func (sl *iShellLinkW) setWorkingDirectory(dir string) error {
	ptr, err := syscall.UTF16PtrFromString(dir)
	if err != nil {
		return fmt.Errorf("shortcut working dir %q: %w", dir, err)
	}
	r1, _, _ := syscall.SyscallN(sl.vtbl.SetWorkingDirectory, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(ptr)))
	if hrFailed(r1) {
		return formatHR("IShellLinkW.SetWorkingDirectory", r1)
	}
	return nil
}

func (sl *iShellLinkW) setArguments(args string) error {
	ptr, err := syscall.UTF16PtrFromString(args)
	if err != nil {
		return fmt.Errorf("shortcut arguments %q: %w", args, err)
	}
	r1, _, _ := syscall.SyscallN(sl.vtbl.SetArguments, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(ptr)))
	if hrFailed(r1) {
		return formatHR("IShellLinkW.SetArguments", r1)
	}
	return nil
}

func (sl *iShellLinkW) setIconLocation(iconPath string, index int32) error {
	ptr, err := syscall.UTF16PtrFromString(iconPath)
	if err != nil {
		return fmt.Errorf("shortcut icon %q: %w", iconPath, err)
	}
	r1, _, _ := syscall.SyscallN(sl.vtbl.SetIconLocation, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(ptr)), uintptr(uint32(index)))
	if hrFailed(r1) {
		return formatHR("IShellLinkW.SetIconLocation", r1)
	}
	return nil
}

func (sl *iShellLinkW) queryPersistFile() (*iPersistFile, error) {
	var pf *iPersistFile
	r1, _, _ := syscall.SyscallN(
		sl.vtbl.QueryInterface,
		uintptr(unsafe.Pointer(sl)),
		uintptr(unsafe.Pointer(&iidIPersistFile)),
		uintptr(unsafe.Pointer(&pf)),
	)
	if hrFailed(r1) || pf == nil {
		return nil, formatHR("IShellLinkW.QueryInterface(IPersistFile)", r1)
	}
	return pf, nil
}

func (sl *iShellLinkW) queryPropertyStore() (*iPropertyStore, error) {
	var ps *iPropertyStore
	r1, _, _ := syscall.SyscallN(
		sl.vtbl.QueryInterface,
		uintptr(unsafe.Pointer(sl)),
		uintptr(unsafe.Pointer(&iidIPropertyStore)),
		uintptr(unsafe.Pointer(&ps)),
	)
	if hrFailed(r1) || ps == nil {
		return nil, formatHR("IShellLinkW.QueryInterface(IPropertyStore)", r1)
	}
	return ps, nil
}

func (sl *iShellLinkW) setAppUserModelID(id string) error {
	ps, err := sl.queryPropertyStore()
	if err != nil {
		return err
	}
	defer ps.release()

	ptr, err := syscall.UTF16PtrFromString(id)
	if err != nil {
		return fmt.Errorf("shortcut AppUserModelID %q: %w", id, err)
	}
	pv := propVariant{
		vt:  vtLPWSTR,
		val: unsafe.Pointer(ptr),
	}
	r1, _, _ := syscall.SyscallN(
		ps.vtbl.SetValue,
		uintptr(unsafe.Pointer(ps)),
		uintptr(unsafe.Pointer(&pkeyAppUserModelID)),
		uintptr(unsafe.Pointer(&pv)),
	)
	runtime.KeepAlive(ptr)
	if hrFailed(r1) {
		return formatHR("IPropertyStore.SetValue(AppUserModelID)", r1)
	}
	r1, _, _ = syscall.SyscallN(ps.vtbl.Commit, uintptr(unsafe.Pointer(ps)))
	if hrFailed(r1) {
		return formatHR("IPropertyStore.Commit", r1)
	}
	return nil
}

func checkPersistFileSaveHR(r1 uintptr) error {
	// Per Microsoft's IPersistFile::Save contract, ONLY S_OK (0) means saved;
	// S_FALSE (1) means not saved and must be treated as an error.
	if int32(r1) != 0 {
		return formatHR("IPersistFile.Save", r1)
	}
	return nil
}

func (pf *iPersistFile) save(path string, remember bool) error {
	ptr, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return fmt.Errorf("shortcut path %q: %w", path, err)
	}
	var rem uintptr
	if remember {
		rem = 1
	}
	r1, _, _ := syscall.SyscallN(pf.vtbl.Save, uintptr(unsafe.Pointer(pf)), uintptr(unsafe.Pointer(ptr)), rem)
	return checkPersistFileSaveHR(r1)
}

func writeOneShortcutCOM(it shortcutSpec) error {
	if it.path == "" {
		return errors.New("shortcut path is empty")
	}
	if it.target == "" {
		return fmt.Errorf("shortcut target for %q is empty", it.path)
	}
	absPath, err := filepath.Abs(it.path)
	if err != nil {
		return fmt.Errorf("resolve shortcut path %q: %w", it.path, err)
	}
	var sl *iShellLinkW
	r1, _, _ := procCoCreateInstance.Call(
		uintptr(unsafe.Pointer(&clsidShellLink)),
		0,
		clsctxInprocServer,
		uintptr(unsafe.Pointer(&iidIShellLinkW)),
		uintptr(unsafe.Pointer(&sl)),
	)
	if hrFailed(r1) || sl == nil {
		return formatHR("CoCreateInstance(CLSID_ShellLink)", r1)
	}
	defer sl.release()

	if err := sl.setPath(it.target); err != nil {
		return err
	}
	if wd := filepath.Dir(it.target); wd != "" && wd != "." {
		if err := sl.setWorkingDirectory(wd); err != nil {
			return err
		}
	}
	if it.args != "" {
		if err := sl.setArguments(it.args); err != nil {
			return err
		}
	}
	if it.icon != "" && fileExists(it.icon) {
		if err := sl.setIconLocation(it.icon, 0); err != nil {
			return err
		}
	}
	if it.appUserModelID != "" {
		if err := sl.setAppUserModelID(it.appUserModelID); err != nil {
			return err
		}
	}
	pf, err := sl.queryPersistFile()
	if err != nil {
		return err
	}
	defer pf.release()

	if err := pf.save(absPath, true); err != nil {
		return fmt.Errorf("save %s: %w", absPath, err)
	}
	return nil
}

// writeShortcutsCOM creates all Windows .lnk shortcuts directly via native
// Win32 COM (IShellLinkW + IPersistFile) without spawning PowerShell or any
// scripting host (avoiding AV/HIPS blocks such as Huorong HipsDaemon).
func writeShortcutsCOM(items []shortcutSpec) error {
	return withCOMApartment(func() error {
		for _, it := range items {
			if err := writeOneShortcutCOM(it); err != nil {
				return err
			}
		}
		return nil
	})
}

func shellExecuteOpen(target string) error {
	if target == "" {
		return errors.New("ShellExecuteW target is empty")
	}
	verbPtr, err := syscall.UTF16PtrFromString("open")
	if err != nil {
		return err
	}
	targetPtr, err := syscall.UTF16PtrFromString(target)
	if err != nil {
		return err
	}
	return withCOMApartment(func() error {
		r1, _, callErr := procShellExecuteW.Call(
			0,
			uintptr(unsafe.Pointer(verbPtr)),
			uintptr(unsafe.Pointer(targetPtr)),
			0,
			0,
			swShowNormal,
		)
		if r1 <= 32 {
			return fmt.Errorf("ShellExecuteW(%s) failed: code=%d err=%v", target, r1, callErr)
		}
		return nil
	})
}

func openDefaultBrowserSettingsErr() error {
	return shellExecuteOpen("ms-settings:defaultapps")
}
