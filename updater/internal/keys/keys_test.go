package keys

import (
	"crypto/ed25519"
	"testing"
)

func TestDefaultKeys(t *testing.T) {
	ks, err := DefaultKeys()
	if err != nil {
		t.Fatalf("DefaultKeys failed: %v", err)
	}
	if len(ks) < 2 {
		t.Fatalf("expected at least 2 pinned keys (root + release), got %d", len(ks))
	}
	var hasRoot, hasRelease bool
	for _, k := range ks {
		if len(k.PublicKey) != ed25519.PublicKeySize {
			t.Fatalf("key %s has invalid public key size %d", k.ID, len(k.PublicKey))
		}
		if k.Role == RoleRoot {
			hasRoot = true
		}
		if k.Role == RoleRelease {
			hasRelease = true
		}
	}
	if !hasRoot || !hasRelease {
		t.Fatalf("expected both root and release keys configured (root=%v release=%v)", hasRoot, hasRelease)
	}
}
