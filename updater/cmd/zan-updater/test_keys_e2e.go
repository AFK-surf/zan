//go:build zan_test_keys

package main

import (
	"crypto/ed25519"
	"encoding/base64"
	"fmt"
	"os"
	"strings"

	"github.com/AFK-surf/zan/updater/internal/keys"
)

// testKeysBuild lets this unsigned CI updater run the unsigned Setups it is tested with.
const testKeysBuild = true

// extraTestPinnedKeys is compiled ONLY when building with `-tags zan_test_keys`
// for Windows CI process-level self-replacement E2E. Production builds never compile this file.
func extraTestPinnedKeys() ([]keys.PinnedKey, error) {
	raw := strings.TrimSpace(os.Getenv("ZAN_TEST_PINNED_KEY_B64"))
	if raw == "" {
		return nil, nil
	}
	pub, err := base64.StdEncoding.DecodeString(raw)
	if err != nil || len(pub) != ed25519.PublicKeySize {
		return nil, fmt.Errorf("invalid ZAN_TEST_PINNED_KEY_B64")
	}
	return []keys.PinnedKey{{ID: "test-rel-1", Role: keys.RoleRelease, PublicKey: ed25519.PublicKey(pub)}}, nil
}
