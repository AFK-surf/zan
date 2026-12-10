//go:build windows

package winres

import (
	"syscall"
	"testing"
	"unsafe"
)

// Ground truth: the resources must be readable through the same Win32 APIs
// Explorer, Task Manager and third-party tools use, not just our own parser.
func TestWin32APIsReadLinkedVersionAndIcon(t *testing.T) {
	syso, err := BuildSyso(readZanIco(t), testInfo)
	if err != nil {
		t.Fatal(err)
	}
	exe, err := syscall.UTF16PtrFromString(linkWindowsExe(t, syso))
	if err != nil {
		t.Fatal(err)
	}

	version := syscall.NewLazyDLL("version.dll")
	size, _, _ := version.NewProc("GetFileVersionInfoSizeW").Call(uintptr(unsafe.Pointer(exe)), 0)
	if size == 0 {
		t.Fatal("GetFileVersionInfoSizeW found no version resource")
	}
	buf := make([]byte, size)
	if ok, _, e := version.NewProc("GetFileVersionInfoW").Call(
		uintptr(unsafe.Pointer(exe)), 0, size, uintptr(unsafe.Pointer(&buf[0]))); ok == 0 {
		t.Fatalf("GetFileVersionInfoW: %v", e)
	}
	query := version.NewProc("VerQueryValueW")
	for key, want := range map[string]string{
		"CompanyName":      "AFK-surf",
		"FileDescription":  "Zan",
		"FileVersion":      "0.3.7-rc.1",
		"InternalName":     "ZanLauncher",
		"LegalCopyright":   "Copyright AFK-surf contributors",
		"OriginalFilename": "ZanLauncher.exe",
		"ProductName":      "Zan",
		"ProductVersion":   "0.3.7-rc.1",
	} {
		sub, _ := syscall.UTF16PtrFromString(`\StringFileInfo\040904b0\` + key)
		var val *uint16
		var n uint32
		if ok, _, _ := query.Call(uintptr(unsafe.Pointer(&buf[0])), uintptr(unsafe.Pointer(sub)),
			uintptr(unsafe.Pointer(&val)), uintptr(unsafe.Pointer(&n))); ok == 0 || val == nil || n == 0 {
			t.Fatalf("VerQueryValueW(%s) found nothing", key)
		}
		if got := syscall.UTF16ToString(unsafe.Slice(val, n)); got != want {
			t.Fatalf("%s = %q, want %q", key, got, want)
		}
	}

	// ExtractIconExW with index -1 returns the number of icon groups in the file.
	if n, _, _ := syscall.NewLazyDLL("shell32.dll").NewProc("ExtractIconExW").Call(
		uintptr(unsafe.Pointer(exe)), ^uintptr(0), 0, 0, 0); n != 1 {
		t.Fatalf("ExtractIconExW reports %d icon groups, want 1", n)
	}
	user32 := syscall.NewLazyDLL("user32.dll")
	for _, px := range []uintptr{16, 32, 48, 256} {
		var icon, id uintptr
		if n, _, _ := user32.NewProc("PrivateExtractIconsW").Call(uintptr(unsafe.Pointer(exe)), 0, px, px,
			uintptr(unsafe.Pointer(&icon)), uintptr(unsafe.Pointer(&id)), 1, 0); n != 1 || icon == 0 {
			t.Fatalf("PrivateExtractIconsW could not load the %d px icon (n=%d)", px, n)
		}
		user32.NewProc("DestroyIcon").Call(icon)
	}
}
