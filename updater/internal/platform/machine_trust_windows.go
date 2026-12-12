//go:build windows

package platform

import (
	"encoding/hex"
	"errors"
	"fmt"
	"runtime"
	"syscall"
	"unsafe"
)

// MachineInstallerMutexName is the mutex zan-installer.nsi and the ZANSFX02
// machine Setup hold while they install or uninstall.
const MachineInstallerMutexName = `Global\ZanMachineInstallerLock`

var (
	modWintrust                      = syscall.NewLazyDLL("wintrust.dll")
	modCrypt32                       = syscall.NewLazyDLL("crypt32.dll")
	procWinVerifyTrust               = modWintrust.NewProc("WinVerifyTrust")
	procWTHelperProvDataFromState    = modWintrust.NewProc("WTHelperProvDataFromStateData")
	procWTHelperGetProvSignerFromChn = modWintrust.NewProc("WTHelperGetProvSignerFromChain")
	procCertGetNameStringW           = modCrypt32.NewProc("CertGetNameStringW")
	procCertGetCertContextProperty   = modCrypt32.NewProc("CertGetCertificateContextProperty")
	procCreateMutexW                 = modKernel32Win.NewProc("CreateMutexW")
	procReleaseMutex                 = modKernel32Win.NewProc("ReleaseMutex")
)

// TryMachineInstallerLock takes the installer mutex without waiting. The
// mutex belongs to a thread, so the calling goroutine stays on its thread
// until release.
func TryMachineInstallerLock() (func(), bool, error) {
	name, _ := syscall.UTF16PtrFromString(MachineInstallerMutexName)
	runtime.LockOSThread()
	h, _, callErr := procCreateMutexW.Call(0, 0, uintptr(unsafe.Pointer(name)))
	if h == 0 {
		runtime.UnlockOSThread()
		return nil, false, fmt.Errorf("CreateMutexW(%s): %w", MachineInstallerMutexName, callErr)
	}
	switch r, _, _ := procWaitForSingle.Call(h, 0); r {
	case 0, 0x80: // WAIT_OBJECT_0, WAIT_ABANDONED
		return func() {
			_, _, _ = procReleaseMutex.Call(h)
			_, _, _ = procCloseHandleWin.Call(h)
			runtime.UnlockOSThread()
		}, true, nil
	}
	_, _, _ = procCloseHandleWin.Call(h)
	runtime.UnlockOSThread()
	return nil, false, nil
}

type winGUIDTrust = winGUID

// WINTRUST_ACTION_GENERIC_VERIFY_V2 {00AAC56B-CD44-11d0-8CC2-00C04FC295EE}
var actionGenericVerifyV2 = winGUIDTrust{0x00AAC56B, 0xCD44, 0x11d0, [8]byte{0x8C, 0xC2, 0x00, 0xC0, 0x4F, 0xC2, 0x95, 0xEE}}

type wintrustFileInfo struct {
	cbStruct       uint32
	pcwszFilePath  *uint16
	hFile          uintptr
	pgKnownSubject uintptr
}

type wintrustData struct {
	cbStruct            uint32
	pPolicyCallbackData uintptr
	pSIPClientData      uintptr
	dwUIChoice          uint32
	fdwRevocationChecks uint32
	dwUnionChoice       uint32
	pFile               *wintrustFileInfo
	dwStateAction       uint32
	hWVTStateData       uintptr
	pwszURLReference    *uint16
	dwProvFlags         uint32
	dwUIContext         uint32
	pSignatureSettings  uintptr
}

// ErrNotAuthenticodeSigned is a file without an embedded signature.
var ErrNotAuthenticodeSigned = errors.New("no Authenticode signature")

// SignerIdentity is who signed a file, as machine-apply pins it: the full
// subject DN of the signing certificate and the SHA-256 thumbprint of the CA
// certificate that issued it. A renewed certificate (new key, same subject,
// same issuing CA) keeps the identity; another subject, or the same name from
// another CA, does not. Moving to a new issuing CA takes one release signed
// under both identities' trust: the old updater installs it, the new one pins it.
type SignerIdentity struct {
	Subject      string
	IssuerSHA256 string
}

func certSubjectDN(cert uintptr) string {
	strType := uint32(3) // CERT_X500_NAME_STR
	buf := make([]uint16, 1024)
	n, _, _ := procCertGetNameStringW.Call(cert, 2 /* CERT_NAME_RDN_TYPE */, 0, uintptr(unsafe.Pointer(&strType)), uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)))
	if n <= 1 {
		return ""
	}
	return syscall.UTF16ToString(buf[:n])
}

func certSHA256(cert uintptr) string {
	var sum [32]byte
	n := uint32(len(sum))
	if ok, _, _ := procCertGetCertContextProperty.Call(cert, 107 /* CERT_SHA256_HASH_PROP_ID */, uintptr(unsafe.Pointer(&sum[0])), uintptr(unsafe.Pointer(&n))); ok == 0 || n != 32 {
		return ""
	}
	return hex.EncodeToString(sum[:])
}

// AuthenticodeSigner verifies path's embedded Authenticode signature with
// WinVerifyTrust (chain to a trusted root, file digest intact) and returns the
// signer's identity.
func AuthenticodeSigner(path string) (SignerIdentity, error) {
	var id SignerIdentity
	p, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return id, err
	}
	fi := wintrustFileInfo{cbStruct: uint32(unsafe.Sizeof(wintrustFileInfo{})), pcwszFilePath: p}
	wd := wintrustData{
		cbStruct:            uint32(unsafe.Sizeof(wintrustData{})),
		dwUIChoice:          2, // WTD_UI_NONE
		fdwRevocationChecks: 0, // WTD_REVOKE_NONE: the updater may run offline
		dwUnionChoice:       1, // WTD_CHOICE_FILE
		pFile:               &fi,
		dwStateAction:       1,                       // WTD_STATEACTION_VERIFY
		dwProvFlags:         0x00001000 | 0x00000080, // WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE
	}
	rc, _, _ := procWinVerifyTrust.Call(^uintptr(0), uintptr(unsafe.Pointer(&actionGenericVerifyV2)), uintptr(unsafe.Pointer(&wd)))
	defer func() {
		wd.dwStateAction = 2 // WTD_STATEACTION_CLOSE
		_, _, _ = procWinVerifyTrust.Call(^uintptr(0), uintptr(unsafe.Pointer(&actionGenericVerifyV2)), uintptr(unsafe.Pointer(&wd)))
	}()
	switch uint32(rc) {
	case 0:
	case 0x800B0100: // TRUST_E_NOSIGNATURE
		return id, fmt.Errorf("%s: %w", path, ErrNotAuthenticodeSigned)
	default:
		return id, fmt.Errorf("%s: Authenticode verification failed (0x%08X)", path, uint32(rc))
	}
	prov, _, _ := procWTHelperProvDataFromState.Call(wd.hWVTStateData)
	if prov == 0 {
		return id, fmt.Errorf("%s: no provider data after verification", path)
	}
	sgnr, _, _ := procWTHelperGetProvSignerFromChn.Call(prov, 0, 0, 0)
	if sgnr == 0 {
		return id, fmt.Errorf("%s: no signer after verification", path)
	}
	// CRYPT_PROVIDER_SGNR (x64): cbStruct, sftVerifyAsOf, csCertChain @12, pasCertChain @16.
	count := *(*uint32)(unsafe.Add(unsafe.Pointer(nil), sgnr+12))
	chain := *(*uintptr)(unsafe.Add(unsafe.Pointer(nil), sgnr+16))
	if chain == 0 || count < 2 {
		return id, fmt.Errorf("%s: signer chain has %d certificates", path, count)
	}
	// CRYPT_PROVIDER_CERT: cbStruct @0 (the element size), pCert @8.
	stride := uintptr(*(*uint32)(unsafe.Add(unsafe.Pointer(nil), chain)))
	leaf := *(*uintptr)(unsafe.Add(unsafe.Pointer(nil), chain+8))
	issuer := *(*uintptr)(unsafe.Add(unsafe.Pointer(nil), chain+stride+8))
	id = SignerIdentity{Subject: certSubjectDN(leaf), IssuerSHA256: certSHA256(issuer)}
	if id.Subject == "" || id.IssuerSHA256 == "" {
		return SignerIdentity{}, fmt.Errorf("%s: unreadable signer certificate", path)
	}
	return id, nil
}

// NewSignedExeVerifier is machine-apply's VerifySignedExe. A candidate Setup
// must carry a valid Authenticode signature, and when the updater running it
// is signed (a release), the same SignerIdentity. An updater whose own
// signature fails to verify refuses every candidate. An unsigned updater (a
// development build) only checks the candidate's signature, and with
// allowUnsignedSelf (zan_test_keys builds, which trust only test manifest keys)
// also accepts an unsigned candidate; a broken signature is refused all the same.
func NewSignedExeVerifier(selfPath string, allowUnsignedSelf bool, signer func(string) (SignerIdentity, error)) func(string) error {
	if signer == nil {
		signer = AuthenticodeSigner
	}
	return func(candidate string) error {
		self, selfErr := signer(selfPath)
		selfUnsigned := errors.Is(selfErr, ErrNotAuthenticodeSigned)
		if selfErr != nil && !selfUnsigned {
			return fmt.Errorf("this updater's own signature does not verify, refusing to run any Setup: %w", selfErr)
		}
		got, err := signer(candidate)
		if selfUnsigned && allowUnsignedSelf && errors.Is(err, ErrNotAuthenticodeSigned) {
			return nil
		}
		if err != nil {
			return err
		}
		if !selfUnsigned && got != self {
			return fmt.Errorf("candidate Setup is signed by %q (issuer %s), not by %q (issuer %s) who signed this updater", got.Subject, got.IssuerSHA256, self.Subject, self.IssuerSHA256)
		}
		return nil
	}
}
