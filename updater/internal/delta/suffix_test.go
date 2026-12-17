package delta

import (
	"bytes"
	"math/rand"
	"testing"
)

func TestSuffixArray(t *testing.T) {
	check := func(old []byte) {
		t.Helper()
		sa := suffixArray(old)
		if len(sa) != len(old)+1 || sa[0] != int32(len(old)) {
			t.Fatalf("invalid suffix array header for n=%d", len(old))
		}
		seen := make([]bool, len(sa))
		for i, p := range sa {
			if p < 0 || int(p) >= len(sa) || seen[p] {
				t.Fatalf("n=%d: invalid or duplicate offset sa[%d]=%d", len(old), i, p)
			}
			seen[p] = true
			if i > 0 && bytes.Compare(old[sa[i-1]:], old[p:]) >= 0 {
				t.Fatalf("n=%d: offsets %d and %d out of order at rank %d", len(old), sa[i-1], p, i)
			}
		}
	}
	rng := rand.New(rand.NewSource(84))
	for n := 0; n <= 64; n++ {
		data := make([]byte, n)
		check(data)
		check(bytes.Repeat([]byte{255, 0, 1}, n)[:n])
		rng.Read(data)
		check(data)
	}
	for n := 1; n <= 12; n++ {
		data := make([]byte, n)
		for mask := 0; mask < 1<<n; mask++ {
			for i := range data {
				data[i] = byte(mask >> i & 1)
			}
			check(data)
		}
	}
	for _, alphabet := range []int{2, 5, 256} {
		data := make([]byte, 65537)
		for i := range data {
			data[i] = byte(rng.Intn(alphabet))
		}
		copy(data, "\x7fELF")
		copy(data[4096:], "\xcf\xfa\xed\xfe")
		check(data)
	}
}

// referenceSearch retains the original truncated comparison and tie break.
func referenceSearch(I []int32, oldBytes, target []byte) (int, int) {
	st := 0
	en := len(oldBytes)
	for en-st >= 2 {
		mid := st + (en-st)/2
		off := int(I[mid])
		cmpLen := len(oldBytes) - off
		if len(target) < cmpLen {
			cmpLen = len(target)
		}
		if bytes.Compare(oldBytes[off:off+cmpLen], target[:cmpLen]) < 0 {
			st = mid
		} else {
			en = mid
		}
	}
	x := matchLen(oldBytes[I[st]:], target)
	y := matchLen(oldBytes[I[en]:], target)
	if x > y {
		return x, int(I[st])
	}
	return y, int(I[en])
}

func TestSearchSA(t *testing.T) {
	rng := rand.New(rand.NewSource(42))
	for _, n := range []int{0, 1, 2, 63, 65535, 65536, 65537, 131073} {
		old := make([]byte, n)
		rng.Read(old)
		if n > 0 {
			old[n-1] = 0xff
		}
		sa := suffixArray(old)
		ranks := prefixRanks(old)
		check := func(target []byte) {
			t.Helper()
			x, p := referenceSearch(sa, old, target)
			if y, q := searchSA(sa, old, target, ranks); x != y || p != q {
				t.Fatalf("n=%d target=%x: got (%d,%d), want (%d,%d)", n, target, y, q, x, p)
			}
		}
		check(nil)
		check([]byte{0xff})
		for k := 0; k < 1<<16; k++ {
			check([]byte{byte(k >> 8), byte(k), 0xff})
		}
		for i := 0; i < min(n, 2048); i++ {
			p := rng.Intn(n)
			check(old[p:min(n, p+64)])
		}
	}
}

// The very first midpoint is the one-byte suffix "a". It compares
// equal to "ab" under truncation even though an exact match exists later.
func TestSearchShortMidpoint(t *testing.T) {
	old := make([]byte, 1<<16)
	copy(old[32767:], "ab")
	for i := 32769; i < len(old); i++ {
		old[i] = 'a'
	}
	sa := suffixArray(old)
	if sa[len(old)/2] != int32(len(old)-1) {
		t.Fatal("expected one-byte suffix at midpoint")
	}
	if length, pos := searchSA(sa, old, []byte("ab"), prefixRanks(old)); length != 1 || pos != len(old)-1 {
		t.Fatalf("got (%d,%d), want (1,%d)", length, pos, len(old)-1)
	}
}
