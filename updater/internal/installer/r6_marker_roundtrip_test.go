package installer_test

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/installer"
)

func TestLegacyStagingRegistrationLeavesReadableMarker(t *testing.T) {
	for _, version := range []string{"0.3.3", "0.3.3-preview.20261208.1234567890"} {
		t.Run(version, func(t *testing.T) {
			root := t.TempDir()
			marker := filepath.Join(root, installer.MarkerFile)
			original := []byte("zan=" + version + "\r\nlayout=versioned-v1\r\n")
			if err := os.WriteFile(marker, original, 0600); err != nil {
				t.Fatal(err)
			}
			if _, err := installer.VerifyOwnedInstall(root); err != nil {
				t.Fatalf("initial install: %v", err)
			}
			err := installer.RecordOwnedStagingDir(root, ".staging-app-0.3.4-test")
			if err != nil {
				after, readErr := os.ReadFile(marker)
				if readErr != nil || !bytes.Equal(original, after) {
					t.Fatalf("failed migration changed original marker")
				}
			}
			if _, verifyErr := installer.VerifyOwnedInstall(root); verifyErr != nil {
				t.Fatalf("version length %d: registration returned %v, verification after registration: %v", len(version), err, verifyErr)
			}
		})
	}
}
