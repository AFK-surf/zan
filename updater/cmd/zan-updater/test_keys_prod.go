//go:build !zan_test_keys

package main

import "github.com/AFK-surf/zan/updater/internal/keys"

func extraTestPinnedKeys() ([]keys.PinnedKey, error) {
	return nil, nil
}

// testKeysBuild: a release updater accepts only Authenticode-signed Setups.
const testKeysBuild = false
