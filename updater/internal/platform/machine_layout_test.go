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

func TestReadBundleVersionFileAndSFXLimit(t *testing.T) {
	dir := t.TempDir()

	// >32-byte macOS preview version: accepted by ReadBundleVersionFile, rejected by ReadBundleVersion (32B SFX ceiling).
	longPreview := "0.4.10-preview.20261212.abcdef123456"
	if len(longPreview) <= 32 {
		t.Fatalf("test fixture %q must exceed 32 bytes", longPreview)
	}
	longPath := filepath.Join(dir, "long-preview.json")
	writeTestFile(t, longPath, "\xef\xbb\xbf"+`{"version":"`+longPreview+`","platform":"darwin-arm64"}`)
	bv, err := ReadBundleVersionFile(longPath)
	if err != nil {
		t.Fatalf("ReadBundleVersionFile rejected >32B preview with BOM: %v", err)
	}
	if bv.Version != longPreview || bv.Platform != "darwin-arm64" {
		t.Fatalf("got %+v, want version=%q platform=darwin-arm64", bv, longPreview)
	}
	if _, err := ReadBundleVersion(longPath); err == nil {
		t.Fatalf("ReadBundleVersion must still enforce 32-byte Windows SFX ceiling for %q", longPreview)
	}

	// Exact 32-byte boundary with UTF-8 BOM: accepted by both.
	exact32 := "0.4.10-preview.20261212.abcdef12"
	if len(exact32) != 32 {
		t.Fatalf("test fixture %q must be 32 bytes, got %d", exact32, len(exact32))
	}
	exactPath := filepath.Join(dir, "exact32.json")
	writeTestFile(t, exactPath, "\xef\xbb\xbf"+`{"version":"`+exact32+`","platform":"win32-x64"}`)
	if got, err := ReadBundleVersion(exactPath); err != nil || got.Version != exact32 {
		t.Fatalf("ReadBundleVersion(exact32) = (%+v, %v), want version=%q", got, err, exact32)
	}
	if got, err := ReadBundleVersionFile(exactPath); err != nil || got.Version != exact32 {
		t.Fatalf("ReadBundleVersionFile(exact32) = (%+v, %v), want version=%q", got, err, exact32)
	}

	// Empty / whitespace-only versions: rejected by both.
	for name, body := range map[string]string{
		"empty":      `{"version":""}`,
		"whitespace": `{"version":"   "}`,
		"missing":    `{"platform":"darwin-arm64"}`,
	} {
		p := filepath.Join(dir, name+".json")
		writeTestFile(t, p, body)
		if _, err := ReadBundleVersionFile(p); err == nil {
			t.Fatalf("ReadBundleVersionFile(%s) expected error, got nil", name)
		}
		if _, err := ReadBundleVersion(p); err == nil {
			t.Fatalf("ReadBundleVersion(%s) expected error, got nil", name)
		}
	}
}
