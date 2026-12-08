package main

import (
	"os"
	"path/filepath"
	"testing"
)

func writeFakeFile(t *testing.T, path, content string) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatalf("mkdir %s: %v", path, err)
	}
	if err := os.WriteFile(path, []byte(content), 0o755); err != nil {
		t.Fatalf("write %s: %v", path, err)
	}
}

func TestResolveActiveAppDirStrictRejectsOldVersionFallback(t *testing.T) {
	instDir := t.TempDir()
	// Healthy older version 0.3.3 exists, but newly active 0.3.4 is missing chrome.exe.
	writeFakeFile(t, filepath.Join(instDir, "app-0.3.3", "chrome.exe"), "old-engine")
	if err := os.MkdirAll(filepath.Join(instDir, "app-0.3.4"), 0o755); err != nil {
		t.Fatal(err)
	}
	writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"0.3.4","appDir":"app-0.3.4"}`)

	// Strict installer launch MUST refuse to silently fall back to app-0.3.3.
	if dir, active, err := resolveActiveAppDir(instDir, true); err == nil {
		t.Fatalf("expected strictCurrent=true to fail when app-0.3.4/chrome.exe is missing, got dir=%q active=%q", dir, active)
	}

	// Daily Start Menu / Desktop launch keeps fallback resilience to app-0.3.3.
	dir, active, err := resolveActiveAppDir(instDir, false)
	if err != nil {
		t.Fatalf("expected strictCurrent=false fallback to succeed, got err=%v", err)
	}
	if active != "app-0.3.3" || dir != filepath.Join(instDir, "app-0.3.3") {
		t.Fatalf("expected fallback to app-0.3.3, got dir=%q active=%q", dir, active)
	}
}

func TestResolveActiveAppDirStrictSucceedsWhenCurrentHasEngine(t *testing.T) {
	instDir := t.TempDir()
	writeFakeFile(t, filepath.Join(instDir, "app-0.3.3", "chrome.exe"), "old")
	writeFakeFile(t, filepath.Join(instDir, "app-0.3.4", "chrome.exe"), "new")
	writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"0.3.4","appDir":"app-0.3.4"}`)

	dir, active, err := resolveActiveAppDir(instDir, true)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if active != "app-0.3.4" || dir != filepath.Join(instDir, "app-0.3.4") {
		t.Fatalf("expected app-0.3.4, got dir=%q active=%q", dir, active)
	}

	// Valid non-semver installer versions (matching installer.ValidateVersion, e.g. 2026.12.08_1)
	// and prerelease versions (e.g. 0.3.4-preview.2) MUST pass strict mode.
	for _, ver := range []string{"2026.12.08_1", "0.3.4-preview.2"} {
		appName := "app-" + ver
		writeFakeFile(t, filepath.Join(instDir, appName, "chrome.exe"), "engine-"+ver)
		writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"`+ver+`","appDir":"`+appName+`"}`)
		dir, active, err := resolveActiveAppDir(instDir, true)
		if err != nil {
			t.Fatalf("expected strictCurrent=true to accept valid installer version %q, got err=%v", ver, err)
		}
		if active != appName || dir != filepath.Join(instDir, appName) {
			t.Fatalf("expected %s, got dir=%q active=%q", appName, dir, active)
		}
	}
}

func TestResolveActiveAppDirStrictRejectsTraversalAndMissingPointer(t *testing.T) {
	instDir := t.TempDir()
	writeFakeFile(t, filepath.Join(instDir, "app-0.3.3", "chrome.exe"), "old")

	// Missing current.json
	if _, _, err := resolveActiveAppDir(instDir, true); err == nil {
		t.Fatalf("expected strictCurrent=true to fail without current.json")
	}

	// Traversal in current.json
	writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"0.3.4","appDir":"../app-0.3.3"}`)
	if _, _, err := resolveActiveAppDir(instDir, true); err == nil {
		t.Fatalf("expected strictCurrent=true to reject traversal appDir")
	}

	// Mismatched version vs appDir (version=0.3.4 pointing at old app-0.3.3)
	writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"0.3.4","appDir":"app-0.3.3"}`)
	if _, _, err := resolveActiveAppDir(instDir, true); err == nil {
		t.Fatalf("expected strictCurrent=true to reject mismatched version/appDir")
	}

	// Empty or non-semver version
	writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"","appDir":"app-0.3.3"}`)
	if _, _, err := resolveActiveAppDir(instDir, true); err == nil {
		t.Fatalf("expected strictCurrent=true to reject empty version")
	}
}
