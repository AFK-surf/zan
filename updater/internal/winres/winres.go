// Package winres emits a Windows resource object (COFF `.syso`, amd64) holding
// an application icon and a VERSIONINFO block. Dropping the file next to a
// `package main` makes `go build` link it, so Zan's Go executables
// (ZanLauncher.exe, zan-updater.exe, Zan Setup / Uninstall.exe) carry the same
// PE identity Windows shows in Explorer, Task Manager and "Open with".
package winres

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"strconv"
	"strings"
	"unicode/utf16"
)

const (
	rtIcon      = 3
	rtGroupIcon = 14
	rtVersion   = 16
	langEnUS    = 0x0409

	// SysoName is the file name `go build` links for GOOS=windows GOARCH=amd64.
	SysoName = "zz_zan_windows_amd64.syso"
)

// VersionInfo is the VERSIONINFO string table. Version is the Zan semver
// ("0.3.7" or "0.3.7-rc.1"); its numeric core becomes FILEVERSION a.b.c.0.
type VersionInfo struct {
	Version          string
	FileDescription  string
	ProductName      string
	CompanyName      string
	LegalCopyright   string
	OriginalFilename string
}

type resource struct {
	typ, id uint32
	data    []byte
}

// BuildSyso returns the COFF object for the given .ico file contents and
// version strings.
func BuildSyso(ico []byte, vi VersionInfo) ([]byte, error) {
	icons, group, err := splitIco(ico)
	if err != nil {
		return nil, err
	}
	ver, err := versionResource(vi)
	if err != nil {
		return nil, err
	}
	// Types ascending (3, 14, 16) and IDs ascending, as the PE format requires.
	res := make([]resource, 0, len(icons)+2)
	for i, img := range icons {
		res = append(res, resource{rtIcon, uint32(i + 1), img})
	}
	res = append(res, resource{rtGroupIcon, 1, group}, resource{rtVersion, 1, ver})
	section, relocs := resourceSection(res)
	return coffObject(section, relocs), nil
}

// splitIco returns each image of an .ico file plus the RT_GROUP_ICON directory
// that references them as RT_ICON IDs 1..n.
func splitIco(ico []byte) (images [][]byte, group []byte, err error) {
	if len(ico) < 6 || binary.LittleEndian.Uint16(ico[0:]) != 0 || binary.LittleEndian.Uint16(ico[2:]) != 1 {
		return nil, nil, errors.New("winres: not an .ico file")
	}
	n := int(binary.LittleEndian.Uint16(ico[4:]))
	if n == 0 || len(ico) < 6+16*n {
		return nil, nil, errors.New("winres: truncated .ico directory")
	}
	g := bytes.NewBuffer(make([]byte, 0, 6+14*n))
	g.Write(ico[:6])
	for i := 0; i < n; i++ {
		e := ico[6+16*i : 22+16*i]
		size, off := binary.LittleEndian.Uint32(e[8:]), binary.LittleEndian.Uint32(e[12:])
		if uint64(off)+uint64(size) > uint64(len(ico)) || size == 0 {
			return nil, nil, fmt.Errorf("winres: .ico image %d out of bounds", i)
		}
		images = append(images, ico[off:off+size])
		g.Write(e[:12]) // width, height, colors, reserved, planes, bit count, byte size
		_ = binary.Write(g, binary.LittleEndian, uint16(i+1))
	}
	return images, g.Bytes(), nil
}

func utf16z(s string) []byte {
	u := append(utf16.Encode([]rune(s)), 0)
	b := make([]byte, 2*len(u))
	for i, c := range u {
		binary.LittleEndian.PutUint16(b[2*i:], c)
	}
	return b
}

func pad4(b []byte) []byte {
	for len(b)%4 != 0 {
		b = append(b, 0)
	}
	return b
}

// verNode encodes one VERSIONINFO node: header, UTF-16 key, value and children,
// each aligned to 32 bits; wLength excludes the node's own trailing padding.
func verNode(key string, textValue bool, valueLen uint16, value []byte, children ...[]byte) []byte {
	b := make([]byte, 6)
	binary.LittleEndian.PutUint16(b[2:], valueLen)
	if textValue {
		binary.LittleEndian.PutUint16(b[4:], 1)
	}
	b = pad4(append(b, utf16z(key)...))
	b = append(b, value...)
	for _, c := range children {
		b = append(pad4(b), c...)
	}
	binary.LittleEndian.PutUint16(b[0:], uint16(len(b)))
	return b
}

func versionResource(vi VersionInfo) ([]byte, error) {
	core, _, _ := strings.Cut(vi.Version, "-")
	parts := strings.Split(core, ".")
	if len(parts) != 3 {
		return nil, fmt.Errorf("winres: version %q is not semver", vi.Version)
	}
	var num [3]uint32
	for i, p := range parts {
		v, err := strconv.ParseUint(p, 10, 16)
		if err != nil {
			return nil, fmt.Errorf("winres: version %q is not semver", vi.Version)
		}
		num[i] = uint32(v)
	}
	fixed := make([]byte, 52)
	ms, ls := num[0]<<16|num[1], num[2]<<16
	for i, v := range []uint32{
		0xFEEF04BD, 0x00010000, // signature, struct version
		ms, ls, ms, ls, // file version, product version
		0x3F, 0, // flags mask, flags
		0x00040004, 1, 0, // VOS_NT_WINDOWS32, VFT_APP, subtype
	} {
		binary.LittleEndian.PutUint32(fixed[4*i:], v)
	}

	internal := strings.TrimSuffix(vi.OriginalFilename, ".exe")
	var strs [][]byte
	for _, kv := range [][2]string{
		{"CompanyName", vi.CompanyName},
		{"FileDescription", vi.FileDescription},
		{"FileVersion", vi.Version},
		{"InternalName", internal},
		{"LegalCopyright", vi.LegalCopyright},
		{"OriginalFilename", vi.OriginalFilename},
		{"ProductName", vi.ProductName},
		{"ProductVersion", vi.Version},
	} {
		if kv[1] == "" {
			return nil, fmt.Errorf("winres: %s is empty", kv[0])
		}
		val := utf16z(kv[1])
		strs = append(strs, verNode(kv[0], true, uint16(len(val)/2), val))
	}
	translation := []byte{0x09, 0x04, 0xB0, 0x04} // en-US, Unicode
	return verNode("VS_VERSION_INFO", false, uint16(len(fixed)), fixed,
		verNode("StringFileInfo", true, 0, nil, verNode("040904b0", true, 0, nil, strs...)),
		verNode("VarFileInfo", true, 0, nil, verNode("Translation", false, 4, translation)),
	), nil
}

// resourceSection lays out a three-level (type / id / language) `.rsrc`
// section. relocs lists the offsets of every data entry's RVA field, which the
// linker rebases onto the section's final address.
func resourceSection(res []resource) (section []byte, relocs []uint32) {
	var types []uint32
	byType := map[uint32][]resource{}
	for _, r := range res {
		if _, ok := byType[r.typ]; !ok {
			types = append(types, r.typ)
		}
		byType[r.typ] = append(byType[r.typ], r)
	}
	const dirSize, entrySize, dataEntrySize = 16, 8, 16
	typeDirOff := uint32(dirSize + entrySize*len(types))
	langDirOff := typeDirOff
	for _, t := range types {
		langDirOff += uint32(dirSize + entrySize*len(byType[t]))
	}
	dataEntryOff := langDirOff + uint32((dirSize+entrySize)*len(res))
	dataOff := dataEntryOff + uint32(dataEntrySize*len(res))

	var dirs, langDirs, dataEntries, data bytes.Buffer
	le := binary.LittleEndian
	dir := func(w *bytes.Buffer, idEntries int) {
		_ = binary.Write(w, le, [3]uint32{})
		_ = binary.Write(w, le, [2]uint16{0, uint16(idEntries)})
	}
	const subdir = 0x80000000
	dir(&dirs, len(types))
	next := typeDirOff
	for _, t := range types {
		_ = binary.Write(&dirs, le, [2]uint32{t, subdir | next})
		next += uint32(dirSize + entrySize*len(byType[t]))
	}
	n := uint32(0)
	for _, t := range types {
		dir(&dirs, len(byType[t]))
		for _, r := range byType[t] {
			_ = binary.Write(&dirs, le, [2]uint32{r.id, subdir | (langDirOff + n*(dirSize+entrySize))})
			dir(&langDirs, 1)
			entry := dataEntryOff + n*dataEntrySize
			_ = binary.Write(&langDirs, le, [2]uint32{langEnUS, entry})
			relocs = append(relocs, entry)
			_ = binary.Write(&dataEntries, le, [4]uint32{dataOff + uint32(data.Len()), uint32(len(r.data)), 0, 0})
			data.Write(r.data)
			for data.Len()%8 != 0 {
				data.WriteByte(0)
			}
			n++
		}
	}
	section = append(dirs.Bytes(), langDirs.Bytes()...)
	section = append(section, dataEntries.Bytes()...)
	return append(section, data.Bytes()...), relocs
}

// coffObject wraps the section in a minimal amd64 COFF object: one `.rsrc`
// section, one IMAGE_REL_AMD64_ADDR32NB relocation per data entry against the
// section symbol, and an empty string table.
func coffObject(section []byte, relocs []uint32) []byte {
	const (
		headerSize, sectionHeaderSize  = 20, 40
		machineAMD64                   = 0x8664
		relAMD64Addr32NB               = 3
		scnInitializedData, scnMemRead = 0x00000040, 0x40000000
		symClassStatic                 = 3
		relocSize                      = 10
	)
	rawOff := uint32(headerSize + sectionHeaderSize)
	relocOff := rawOff + uint32(len(section))
	symOff := relocOff + uint32(relocSize*len(relocs))

	var b bytes.Buffer
	le := binary.LittleEndian
	_ = binary.Write(&b, le, struct {
		Machine, Sections  uint16
		Time, SymOff, Syms uint32
		OptSize, Flags     uint16
	}{machineAMD64, 1, 0, symOff, 1, 0, 0})
	_ = binary.Write(&b, le, struct {
		Name                                             [8]byte
		VSize, VAddr, RawSize, RawOff, RelocOff, LineOff uint32
		Relocs, Lines                                    uint16
		Flags                                            uint32
	}{[8]byte{'.', 'r', 's', 'r', 'c'}, 0, 0, uint32(len(section)), rawOff, relocOff, 0,
		uint16(len(relocs)), 0, scnInitializedData | scnMemRead})
	b.Write(section)
	for _, off := range relocs {
		_ = binary.Write(&b, le, struct {
			Off, Sym uint32
			Type     uint16
		}{off, 0, relAMD64Addr32NB})
	}
	_ = binary.Write(&b, le, struct {
		Name    [8]byte
		Value   uint32
		Section int16
		Type    uint16
		Class   uint8
		Aux     uint8
	}{[8]byte{'.', 'r', 's', 'r', 'c'}, 0, 1, 0, symClassStatic, 0})
	_ = binary.Write(&b, le, uint32(4)) // string table: just its own length
	return b.Bytes()
}
