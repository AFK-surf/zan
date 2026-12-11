package platform

import (
	"os"
	"path/filepath"
	"testing"
)

func writeTestFile(t *testing.T, p, content string) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
		t.Fatalf("mkdir %s: %v", p, err)
	}
	if err := os.WriteFile(p, []byte(content), 0o644); err != nil {
		t.Fatalf("write %s: %v", p, err)
	}
}

func TestMachineAppLayoutRootSingleCondition(t *testing.T) {
	root := t.TempDir()

	// Before Application\zan-version.json exists: false for both root and Application.
	if got, ok := MachineAppLayoutRoot(root); ok || got != "" {
		t.Fatalf("expected false before Application/zan-version.json exists, got (%q, %v)", got, ok)
	}
	if got, ok := MachineAppLayoutRoot(filepath.Join(root, MachineAppDirName)); ok || got != "" {
		t.Fatalf("expected false for Application subdir before zan-version.json exists, got (%q, %v)", got, ok)
	}

	// Presence of Application\zan-version.json alone identifies the machine layout
	// from either <root> (launcher) or <root>\Application (updater / About).
	writeTestFile(t, filepath.Join(root, MachineAppDirName, "zan-version.json"), `{"version":"0.4.6"}`)
	if got, ok := MachineAppLayoutRoot(root); !ok || got != root {
		t.Fatalf("MachineAppLayoutRoot(root) = (%q, %v), want (%q, true)", got, ok, root)
	}
	if got, ok := MachineAppLayoutRoot(filepath.Join(root, MachineAppDirName)); !ok || got != root {
		t.Fatalf("MachineAppLayoutRoot(root/Application) = (%q, %v), want (%q, true)", got, ok, root)
	}
}

func TestValidateMachineAppDir(t *testing.T) {
	root := t.TempDir()
	appDir := filepath.Join(root, MachineAppDirName)

	// Missing zan-version.json -> error
	if _, err := ValidateMachineAppDir(root); err == nil {
		t.Fatalf("expected error when zan-version.json is missing")
	}

	// Corrupt JSON -> error
	writeTestFile(t, filepath.Join(appDir, "zan-version.json"), `{not-json`)
	writeTestFile(t, filepath.Join(appDir, "chrome.exe"), "bin")
	if _, err := ValidateMachineAppDir(root); err == nil {
		t.Fatalf("expected error on corrupt zan-version.json")
	}

	// Invalid version -> error
	writeTestFile(t, filepath.Join(appDir, "zan-version.json"), `{"version":"../bad"}`)
	if _, err := ValidateMachineAppDir(root); err == nil {
		t.Fatalf("expected error on invalid version in zan-version.json")
	}

	// Valid version but missing chrome.exe -> error
	writeTestFile(t, filepath.Join(appDir, "zan-version.json"), `{"version":"0.4.6"}`)
	_ = os.Remove(filepath.Join(appDir, "chrome.exe"))
	if _, err := ValidateMachineAppDir(root); err == nil {
		t.Fatalf("expected error when chrome.exe is missing")
	}

	// Valid zan-version.json + chrome.exe -> succeeds
	writeTestFile(t, filepath.Join(appDir, "chrome.exe"), "bin")
	got, err := ValidateMachineAppDir(root)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if got != appDir {
		t.Fatalf("got %q, want %q", got, appDir)
	}
}
