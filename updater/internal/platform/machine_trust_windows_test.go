//go:build windows

package platform

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// signedReference is an embedded-signed executable a Windows runner or
// developer machine has (Edge ships on every Windows 11 and Server image).
func signedReference(t *testing.T) string {
	t.Helper()
	var tried []string
	for _, p := range []string{
		filepath.Join(os.Getenv("ProgramFiles(x86)"), "Microsoft", "Edge", "Application", "msedge.exe"),
		filepath.Join(os.Getenv("ProgramFiles"), "Git", "cmd", "git.exe"),
	} {
		if _, err := AuthenticodeSigner(p); err == nil {
			return p
		} else {
			tried = append(tried, err.Error())
		}
	}
	if os.Getenv("CI") != "" {
		t.Fatalf("CI runner without an embedded-signed reference executable: %v", tried)
	}
	t.Skipf("no embedded-signed reference executable here: %v", tried)
	return ""
}

func TestAuthenticodeSignerValidTamperedUnsigned(t *testing.T) {
	ref := signedReference(t)
	id, err := AuthenticodeSigner(ref)
	if err != nil || !strings.Contains(id.Subject, "CN=") || len(id.IssuerSHA256) != 64 {
		t.Fatalf("signed %s: signer=%+v err=%v", ref, id, err)
	}

	raw, err := os.ReadFile(ref)
	if err != nil {
		t.Fatal(err)
	}
	tmp := t.TempDir()
	tampered := filepath.Join(tmp, "tampered.exe")
	bad := append([]byte(nil), raw...)
	bad[len(bad)/3] ^= 0xFF
	if err := os.WriteFile(tampered, bad, 0o644); err != nil {
		t.Fatal(err)
	}
	if _, err := AuthenticodeSigner(tampered); err == nil || errors.Is(err, ErrNotAuthenticodeSigned) {
		t.Fatalf("tampered copy: %v, want a failed verification", err)
	}

	unsigned := filepath.Join(tmp, "unsigned.exe")
	if err := os.WriteFile(unsigned, []byte("MZ not a signed image"), 0o644); err != nil {
		t.Fatal(err)
	}
	if _, err := AuthenticodeSigner(unsigned); err == nil {
		t.Fatal("unsigned file verified")
	}
}

func TestSignedExeVerifierPolicy(t *testing.T) {
	afk := SignerIdentity{Subject: "CN=Open Source Developer Peng Xiao, O=Open Source Developer", IssuerSHA256: strings.Repeat("a", 64)}
	renewed := afk
	sameNameOtherCA := SignerIdentity{Subject: afk.Subject, IssuerSHA256: strings.Repeat("b", 64)}
	mallory := SignerIdentity{Subject: "CN=Mallory", IssuerSHA256: afk.IssuerSHA256}
	ids := map[string]SignerIdentity{"release-updater": afk, "good-setup": renewed, "other-ca-setup": sameNameOtherCA, "other-setup": mallory}
	fake := func(p string) (SignerIdentity, error) {
		switch p {
		case "tampered-setup", "broken-updater":
			return SignerIdentity{}, errors.New("Authenticode verification failed (0x80096010)")
		case "unsigned-setup", "dev-updater":
			return SignerIdentity{}, ErrNotAuthenticodeSigned
		}
		return ids[p], nil
	}
	for _, tc := range []struct {
		self, candidate string
		testKeys, ok    bool
	}{
		{"release-updater", "good-setup", false, true},
		{"release-updater", "other-setup", false, false},
		{"release-updater", "other-ca-setup", false, false},
		{"release-updater", "tampered-setup", false, false},
		{"release-updater", "unsigned-setup", false, false},
		{"release-updater", "unsigned-setup", true, false},
		{"broken-updater", "good-setup", false, false},
		{"broken-updater", "unsigned-setup", true, false},
		{"dev-updater", "good-setup", false, true},
		{"dev-updater", "unsigned-setup", false, false},
		{"dev-updater", "unsigned-setup", true, true},
		{"dev-updater", "tampered-setup", true, false},
	} {
		err := NewSignedExeVerifier(tc.self, tc.testKeys, fake)(tc.candidate)
		if (err == nil) != tc.ok {
			t.Errorf("self=%s candidate=%s testKeys=%v: err=%v, want ok=%v", tc.self, tc.candidate, tc.testKeys, err, tc.ok)
		}
	}
}

func TestTryMachineInstallerLockIsExclusive(t *testing.T) {
	release, ok, err := TryMachineInstallerLock()
	if err != nil || !ok {
		t.Skipf("installer mutex unavailable here (an installer may be running): ok=%v err=%v", ok, err)
	}
	done := make(chan bool)
	go func() {
		r2, ok2, _ := TryMachineInstallerLock()
		if ok2 {
			r2()
		}
		done <- ok2
	}()
	if <-done {
		t.Fatal("a second holder took the installer mutex")
	}
	release()
	r3, ok3, err := TryMachineInstallerLock()
	if !ok3 || err != nil {
		t.Fatalf("mutex not free after release: ok=%v err=%v", ok3, err)
	}
	r3()
}
