package winres

import (
	"bytes"
	"debug/pe"
	"encoding/binary"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
	"unicode/utf16"
)

var testInfo = VersionInfo{
	Version:          "0.3.7-rc.1",
	FileDescription:  "Zan",
	ProductName:      "Zan",
	CompanyName:      "AFK-surf",
	LegalCopyright:   "Copyright AFK-surf contributors",
	OriginalFilename: "ZanLauncher.exe",
}

func readZanIco(t *testing.T) []byte {
	t.Helper()
	ico, err := os.ReadFile(filepath.Join("..", "..", "..", "scripts", "release", "zan.ico"))
	if err != nil {
		t.Fatal(err)
	}
	return ico
}

// linkWindowsExe links a trivial windows/amd64 program together with the
// generated .syso using the real Go linker and returns the executable path.
func linkWindowsExe(t *testing.T, syso []byte) string {
	t.Helper()
	dir := t.TempDir()
	for name, body := range map[string][]byte{
		"go.mod":  []byte("module zanwinres\n\ngo 1.25\n"),
		"main.go": []byte("package main\n\nfunc main() {}\n"),
		SysoName:  syso,
	} {
		if err := os.WriteFile(filepath.Join(dir, name), body, 0o644); err != nil {
			t.Fatal(err)
		}
	}
	exe := filepath.Join(dir, "out.exe")
	cmd := exec.Command("go", "build", "-ldflags", "-H=windowsgui -s -w", "-o", exe, ".")
	cmd.Dir = dir
	cmd.Env = append(os.Environ(), "GOOS=windows", "GOARCH=amd64", "CGO_ENABLED=0", "GOFLAGS=-mod=mod", "GOWORK=off")
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("go build with .syso failed: %v\n%s", err, out)
	}
	return exe
}

// peResources walks the linked executable's resource directory through its
// PE data directory and returns type -> id -> bytes.
func peResources(t *testing.T, exe string) map[uint32]map[uint32][]byte {
	t.Helper()
	f, err := pe.Open(exe)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	oh, ok := f.OptionalHeader.(*pe.OptionalHeader64)
	if !ok {
		t.Fatalf("not a PE32+ image: %T", f.OptionalHeader)
	}
	rsrcDir := oh.DataDirectory[pe.IMAGE_DIRECTORY_ENTRY_RESOURCE]
	sec := f.Section(".rsrc")
	if sec == nil || rsrcDir.VirtualAddress != sec.VirtualAddress || rsrcDir.Size == 0 {
		t.Fatalf("resource data directory %+v does not point at .rsrc %+v", rsrcDir, sec)
	}
	raw, err := sec.Data()
	if err != nil {
		t.Fatal(err)
	}
	le := binary.LittleEndian
	entries := func(off uint32) [][2]uint32 {
		n := uint32(le.Uint16(raw[off+12:])) + uint32(le.Uint16(raw[off+14:]))
		out := make([][2]uint32, n)
		for i := range out {
			e := off + 16 + 8*uint32(i)
			out[i] = [2]uint32{le.Uint32(raw[e:]), le.Uint32(raw[e+4:])}
		}
		return out
	}
	const subdir = 0x80000000
	res := map[uint32]map[uint32][]byte{}
	for _, te := range entries(0) {
		res[te[0]] = map[uint32][]byte{}
		for _, ie := range entries(te[1] &^ subdir) {
			langs := entries(ie[1] &^ subdir)
			if len(langs) != 1 || langs[0][0] != langEnUS || langs[0][1]&subdir != 0 {
				t.Fatalf("resource %d/%d: unexpected language directory %v", te[0], ie[0], langs)
			}
			de := langs[0][1]
			rva, size := le.Uint32(raw[de:]), le.Uint32(raw[de+4:])
			start := rva - sec.VirtualAddress
			if rva < sec.VirtualAddress || uint64(start)+uint64(size) > uint64(len(raw)) {
				t.Fatalf("resource %d/%d: data RVA %#x size %d escapes .rsrc", te[0], ie[0], rva, size)
			}
			res[te[0]][ie[0]] = raw[start : start+size]
		}
	}
	return res
}

// versionStrings decodes the StringFileInfo table of a raw RT_VERSION blob
// independently of the encoder (plain recursive walk of the node tree).
func versionStrings(t *testing.T, blob []byte) (fixed []byte, strs map[string]string) {
	t.Helper()
	le := binary.LittleEndian
	strs = map[string]string{}
	var walk func(b []byte, depth int)
	walk = func(b []byte, depth int) {
		for len(b) >= 6 {
			length, valueLen, isText := int(le.Uint16(b)), int(le.Uint16(b[2:])), le.Uint16(b[4:]) == 1
			if length < 6 || length > len(b) {
				t.Fatalf("bad VERSIONINFO node length %d (remaining %d)", length, len(b))
			}
			node := b[:length]
			var key []uint16
			p := 6
			for ; le.Uint16(node[p:]) != 0; p += 2 {
				key = append(key, le.Uint16(node[p:]))
			}
			p = (p + 2 + 3) &^ 3
			name := string(utf16.Decode(key))
			switch {
			case name == "VS_VERSION_INFO":
				fixed = node[p : p+valueLen]
				walk(node[(p+valueLen+3)&^3:], depth+1)
			case isText && valueLen > 0:
				u := make([]uint16, valueLen-1)
				for i := range u {
					u[i] = le.Uint16(node[p+2*i:])
				}
				strs[name] = string(utf16.Decode(u))
			case isText:
				walk(node[p:], depth+1)
			}
			b = b[min((length+3)&^3, len(b)):]
		}
	}
	walk(blob, 0)
	return fixed, strs
}

func TestBuildSysoLinksIntoWindowsExeWithIconAndVersion(t *testing.T) {
	ico := readZanIco(t)
	syso, err := BuildSyso(ico, testInfo)
	if err != nil {
		t.Fatal(err)
	}
	res := peResources(t, linkWindowsExe(t, syso))

	n := int(binary.LittleEndian.Uint16(ico[4:]))
	if n < 4 || len(res[rtIcon]) != n {
		t.Fatalf("want %d RT_ICON images (>= 4 sizes), got %d", n, len(res[rtIcon]))
	}
	group := res[rtGroupIcon][1]
	if len(group) != 6+14*n || !bytes.Equal(group[:6], ico[:6]) {
		t.Fatalf("RT_GROUP_ICON header/size mismatch: %d bytes", len(group))
	}
	sizes := map[byte]bool{}
	for i := 0; i < n; i++ {
		src := ico[6+16*i : 22+16*i]
		ge := group[6+14*i : 20+14*i]
		id := uint32(binary.LittleEndian.Uint16(ge[12:]))
		off, size := binary.LittleEndian.Uint32(src[12:]), binary.LittleEndian.Uint32(src[8:])
		if !bytes.Equal(ge[:12], src[:12]) || !bytes.Equal(res[rtIcon][id], ico[off:off+size]) {
			t.Fatalf("icon %d: group entry or image bytes differ from zan.ico", i)
		}
		sizes[src[0]] = true
	}
	for _, px := range []byte{16, 32, 48, 0 /* 256 */} {
		if !sizes[px] {
			t.Fatalf("zan.ico lacks the %d px image Windows needs (0 = 256)", px)
		}
	}

	fixed, strs := versionStrings(t, res[rtVersion][1])
	want := map[string]string{
		"CompanyName":      "AFK-surf",
		"FileDescription":  "Zan",
		"FileVersion":      "0.3.7-rc.1",
		"InternalName":     "ZanLauncher",
		"LegalCopyright":   "Copyright AFK-surf contributors",
		"OriginalFilename": "ZanLauncher.exe",
		"ProductName":      "Zan",
		"ProductVersion":   "0.3.7-rc.1",
	}
	if len(strs) != len(want) {
		t.Fatalf("version strings = %v", strs)
	}
	for k, v := range want {
		if strs[k] != v {
			t.Fatalf("%s = %q, want %q", k, strs[k], v)
		}
	}
	le := binary.LittleEndian
	if len(fixed) != 52 || le.Uint32(fixed) != 0xFEEF04BD ||
		le.Uint32(fixed[8:]) != 0<<16|3 || le.Uint32(fixed[12:]) != 7<<16 ||
		le.Uint32(fixed[16:]) != 0<<16|3 || le.Uint32(fixed[20:]) != 7<<16 {
		t.Fatalf("VS_FIXEDFILEINFO does not encode 0.3.7.0: % x", fixed)
	}
}

func TestBuildSysoRejectsBadInput(t *testing.T) {
	ico := readZanIco(t)
	if _, err := BuildSyso([]byte("not an icon"), testInfo); err == nil {
		t.Fatal("non-.ico input must be rejected")
	}
	if _, err := BuildSyso(ico[:40], testInfo); err == nil {
		t.Fatal("truncated .ico must be rejected")
	}
	bad := testInfo
	bad.Version = "0.3"
	if _, err := BuildSyso(ico, bad); err == nil {
		t.Fatal("non-semver version must be rejected")
	}
	empty := testInfo
	empty.FileDescription = ""
	if _, err := BuildSyso(ico, empty); err == nil {
		t.Fatal("an empty version string must be rejected (the defect this package fixes)")
	}
}
