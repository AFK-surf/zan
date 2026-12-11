package main

import (
	"os"
	"path/filepath"
	"runtime"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/platform"
)

func TestResolveBundleLocationsMachineApplicationLayout(t *testing.T) {
	if runtime.GOOS == "darwin" {
		t.Skip("Windows Application layout resolution")
	}
	root := t.TempDir()
	appDir := filepath.Join(root, platform.MachineAppDirName)
	if err := os.MkdirAll(appDir, 0o755); err != nil {
		t.Fatal(err)
	}
	verPath := filepath.Join(appDir, "zan-version.json")
	if err := os.WriteFile(verPath, []byte(`{"version":"0.4.6","platform":"win32-x64"}`), 0o644); err != nil {
		t.Fatal(err)
	}

	// Simulate About's ResolveUpdaterPaths passing --bundle-dir=<root>\Application --install-root=<root>\Application
	bDir, instRoot, vf := resolveBundleLocations(appDir, appDir, "")
	if bDir != appDir {
		t.Fatalf("bundleDir = %q, want %q", bDir, appDir)
	}
	if instRoot != root {
		t.Fatalf("installRoot = %q, want %q", instRoot, root)
	}
	if vf != verPath {
		t.Fatalf("versionFile = %q, want %q", vf, verPath)
	}
}
