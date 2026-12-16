package client

import (
	"context"
	"syscall"
	"unsafe"
)

func systemProxy(context.Context) proxySettings {
	const (
		rrfRegSZ    = 0x00000002
		rrfRegDWORD = 0x00000010
	)
	get := syscall.NewLazyDLL("advapi32.dll").NewProc("RegGetValueW")
	if get.Find() != nil {
		return proxySettings{}
	}
	key, _ := syscall.UTF16PtrFromString(`Software\Microsoft\Windows\CurrentVersion\Internet Settings`)
	read := func(name string, flags uintptr, data unsafe.Pointer, size uint32) syscall.Errno {
		value, _ := syscall.UTF16PtrFromString(name)
		rc, _, _ := get.Call(syscall.HKEY_CURRENT_USER, uintptr(unsafe.Pointer(key)),
			uintptr(unsafe.Pointer(value)), flags, 0, uintptr(data), uintptr(unsafe.Pointer(&size)))
		return syscall.Errno(rc)
	}
	var enabled uint32
	if read("ProxyEnable", rrfRegDWORD, unsafe.Pointer(&enabled), 4) != 0 || enabled != 1 {
		return proxySettings{}
	}
	var buf [16384]uint16
	if read("ProxyServer", rrfRegSZ, unsafe.Pointer(&buf[0]), uint32(unsafe.Sizeof(buf))) != 0 {
		return proxySettings{}
	}
	server := syscall.UTF16ToString(buf[:])
	var override string
	switch read("ProxyOverride", rrfRegSZ, unsafe.Pointer(&buf[0]), uint32(unsafe.Sizeof(buf))) {
	case 0:
		override = syscall.UTF16ToString(buf[:])
	case syscall.ERROR_FILE_NOT_FOUND:
	default:
		return proxySettings{}
	}
	return parseWindowsProxy(true, server, override)
}
