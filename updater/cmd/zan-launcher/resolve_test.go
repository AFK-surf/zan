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

func TestResolveActiveAppDirMachineApplicationLayout(t *testing.T) {
	instDir := t.TempDir()
	writeFakeFile(t, filepath.Join(instDir, "Application", "chrome.exe"), "engine-0.4.6")
	writeFakeFile(t, filepath.Join(instDir, "Application", "zan-version.json"), `{"version":"0.4.6"}`)
	// Higher semver app-* dir beside Application MUST be ignored.
	writeFakeFile(t, filepath.Join(instDir, "app-9.9.9", "chrome.exe"), "decoy")

	dir, active, isMachine, err := resolveActiveAppDir(instDir, false)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if !isMachine || active != "Application" || dir != filepath.Join(instDir, "Application") {
		t.Fatalf("got (%q, %q, %v), want (%q, %q, true)", dir, active, isMachine, filepath.Join(instDir, "Application"), "Application")
	}

	// Also works when launched from Application\ZanLauncher.exe (e.g. About relaunch).
	dir2, active2, isMachine2, err := resolveActiveAppDir(filepath.Join(instDir, "Application"), false)
	if err != nil {
		t.Fatalf("unexpected error from Application subdir: %v", err)
	}
	if !isMachine2 || active2 != "Application" || dir2 != filepath.Join(instDir, "Application") {
		t.Fatalf("got (%q, %q, %v), want (%q, %q, true)", dir2, active2, isMachine2, filepath.Join(instDir, "Application"), "Application")
	}
}

func TestResolveActiveAppDirMachineNeverFallsBackOnCorruptionOrInterruptedSwap(t *testing.T) {
	// 1. Corrupt zan-version.json inside Application MUST fail (no fallback to app-* or Application.old).
	instDir := t.TempDir()
	writeFakeFile(t, filepath.Join(instDir, "Application", "chrome.exe"), "engine")
	writeFakeFile(t, filepath.Join(instDir, "Application", "zan-version.json"), `{corrupt`)
	writeFakeFile(t, filepath.Join(instDir, "Application.old", "chrome.exe"), "old")
	writeFakeFile(t, filepath.Join(instDir, "app-9.9.9", "chrome.exe"), "decoy")
	if dir, active, _, err := resolveActiveAppDir(instDir, false); err == nil {
		t.Fatalf("expected error on corrupt Application/zan-version.json, got (%q, %q)", dir, active)
	}

	// 2. Missing chrome.exe inside Application MUST fail.
	_ = os.Remove(filepath.Join(instDir, "Application", "chrome.exe"))
	writeFakeFile(t, filepath.Join(instDir, "Application", "zan-version.json"), `{"version":"0.4.6"}`)
	if dir, active, _, err := resolveActiveAppDir(instDir, false); err == nil {
		t.Fatalf("expected error when Application/chrome.exe missing, got (%q, %q)", dir, active)
	}

	// 3. Interrupted swap: Application moved to Application.old, Application.staging present,
	// no current.json -> MUST refuse to launch .old, .staging, or app-*.
	interrupted := t.TempDir()
	writeFakeFile(t, filepath.Join(interrupted, ".zan-installed"), "zan=0.4.6\r\nlayout=machine-application-v1\r\n")
	writeFakeFile(t, filepath.Join(interrupted, "Application.old", "chrome.exe"), "old")
	writeFakeFile(t, filepath.Join(interrupted, "Application.old", "zan-version.json"), `{"version":"0.4.6"}`)
	writeFakeFile(t, filepath.Join(interrupted, "Application.staging", "chrome.exe"), "new")
	writeFakeFile(t, filepath.Join(interrupted, "Application.staging", "zan-version.json"), `{"version":"0.4.7"}`)
	writeFakeFile(t, filepath.Join(interrupted, "app-0.4.5", "chrome.exe"), "legacy")
	// Even if a stale current.json exists beside machine marker, broken machine root MUST NOT fall back to SFX.
	writeFakeFile(t, filepath.Join(interrupted, "current.json"), `{"version":"0.4.5","appDir":"app-0.4.5"}`)
	if dir, active, _, err := resolveActiveAppDir(interrupted, false); err == nil {
		t.Fatalf("expected error during interrupted swap with stale current.json, got (%q, %q)", dir, active)
	}

	// 4. Direct launch from inside Application.old or Application.staging MUST be rejected (never portable fallback).
	if dir, active, _, err := resolveActiveAppDir(filepath.Join(interrupted, "Application.old"), false); err == nil {
		t.Fatalf("expected error when launched from Application.old, got (%q, %q)", dir, active)
	}
	if dir, active, _, err := resolveActiveAppDir(filepath.Join(interrupted, "Application.staging"), false); err == nil {
		t.Fatalf("expected error when launched from Application.staging, got (%q, %q)", dir, active)
	}
}

func TestResolveActiveAppDirPortableFlatLayout(t *testing.T) {
	portable := t.TempDir()
	writeFakeFile(t, filepath.Join(portable, "chrome.exe"), "portable")
	writeFakeFile(t, filepath.Join(portable, "zan-version.json"), `{"version":"0.4.6"}`)

	dir, active, isMachine, err := resolveActiveAppDir(portable, false)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if isMachine || active != "" || dir != portable {
		t.Fatalf("got (%q, %q, %v), want (%q, \"\", false)", dir, active, isMachine, portable)
	}
}

func TestResolveActiveAppDirLegacySFXStrictRejectsOldVersionFallback(t *testing.T) {
	instDir := t.TempDir()
	// Healthy older version 0.3.3 exists, but newly active 0.3.4 is missing chrome.exe.
	writeFakeFile(t, filepath.Join(instDir, "app-0.3.3", "chrome.exe"), "old-engine")
	if err := os.MkdirAll(filepath.Join(instDir, "app-0.3.4"), 0o755); err != nil {
		t.Fatal(err)
	}
	writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"0.3.4","appDir":"app-0.3.4"}`)

	// Strict installer launch MUST refuse to silently fall back to app-0.3.3.
	if dir, active, _, err := resolveActiveAppDir(instDir, true); err == nil {
		t.Fatalf("expected strictCurrent=true to fail when app-0.3.4/chrome.exe is missing, got dir=%q active=%q", dir, active)
	}

	// Legacy SFX daily launch keeps fallback resilience to app-0.3.3.
	dir, active, isMachine, err := resolveActiveAppDir(instDir, false)
	if err != nil {
		t.Fatalf("expected strictCurrent=false fallback to succeed, got err=%v", err)
	}
	if isMachine || active != "app-0.3.3" || dir != filepath.Join(instDir, "app-0.3.3") {
		t.Fatalf("expected fallback to app-0.3.3, got dir=%q active=%q isMachine=%v", dir, active, isMachine)
	}
}

func TestResolveActiveAppDirLegacySFXStrictSucceedsWhenCurrentHasEngine(t *testing.T) {
	instDir := t.TempDir()
	writeFakeFile(t, filepath.Join(instDir, "app-0.3.3", "chrome.exe"), "old")
	writeFakeFile(t, filepath.Join(instDir, "app-0.3.4", "chrome.exe"), "new")
	writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"0.3.4","appDir":"app-0.3.4"}`)

	dir, active, isMachine, err := resolveActiveAppDir(instDir, true)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if isMachine || active != "app-0.3.4" || dir != filepath.Join(instDir, "app-0.3.4") {
		t.Fatalf("expected app-0.3.4, got dir=%q active=%q isMachine=%v", dir, active, isMachine)
	}

	for _, ver := range []string{"2026.12.08_1", "0.3.4-preview.2"} {
		appName := "app-" + ver
		writeFakeFile(t, filepath.Join(instDir, appName, "chrome.exe"), "engine-"+ver)
		writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"`+ver+`","appDir":"`+appName+`"}`)
		dir, active, _, err := resolveActiveAppDir(instDir, true)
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
	if _, _, _, err := resolveActiveAppDir(instDir, true); err == nil {
		t.Fatalf("expected strictCurrent=true to fail without current.json")
	}

	// Traversal in current.json
	writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"0.3.4","appDir":"../app-0.3.3"}`)
	if _, _, _, err := resolveActiveAppDir(instDir, true); err == nil {
		t.Fatalf("expected strictCurrent=true to reject traversal appDir")
	}

	// Mismatched version vs appDir (version=0.3.4 pointing at old app-0.3.3)
	writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"0.3.4","appDir":"app-0.3.3"}`)
	if _, _, _, err := resolveActiveAppDir(instDir, true); err == nil {
		t.Fatalf("expected strictCurrent=true to reject mismatched version/appDir")
	}

	// Empty version
	writeFakeFile(t, filepath.Join(instDir, "current.json"), `{"version":"","appDir":"app-0.3.3"}`)
	if _, _, _, err := resolveActiveAppDir(instDir, true); err == nil {
		t.Fatalf("expected strictCurrent=true to reject empty version")
	}
}

func TestResolveUpdaterExeNeverClimbsToParentDir(t *testing.T) {
	// 1. Installed root launcher (<root>\ZanLauncher.exe) picks sibling <root>\zan-updater.exe.
	root := t.TempDir()
	appDir := filepath.Join(root, "Application")
	writeFakeFile(t, filepath.Join(root, "zan-updater.exe"), "root-updater")
	writeFakeFile(t, filepath.Join(appDir, "zan-updater.exe"), "app-updater")
	if got := resolveUpdaterExe(root, appDir, true); got != filepath.Join(root, "zan-updater.exe") {
		t.Fatalf("root launcher got %q, want sibling %q", got, filepath.Join(root, "zan-updater.exe"))
	}

	// 2. Portable directory named "Application" with an unrelated zan-updater.exe in its parent
	// MUST stay inside Application\ and NEVER select the parent directory's zan-updater.exe.
	parent := t.TempDir()
	portableApp := filepath.Join(parent, "Application")
	writeFakeFile(t, filepath.Join(parent, "zan-updater.exe"), "parent-outside-updater")
	writeFakeFile(t, filepath.Join(portableApp, "zan-updater.exe"), "inside-portable-updater")
	if got := resolveUpdaterExe(portableApp, portableApp, true); got != filepath.Join(portableApp, "zan-updater.exe") {
		t.Fatalf("portable Application launcher got %q, want %q", got, filepath.Join(portableApp, "zan-updater.exe"))
	}

	// Even when Application\zan-updater.exe is absent, it MUST NOT climb to parent\zan-updater.exe.
	if err := os.Remove(filepath.Join(portableApp, "zan-updater.exe")); err != nil {
		t.Fatal(err)
	}
	if got := resolveUpdaterExe(portableApp, portableApp, true); got != filepath.Join(portableApp, "zan-updater.exe") {
		t.Fatalf("portable Application launcher without local updater got %q, want %q", got, filepath.Join(portableApp, "zan-updater.exe"))
	}
}
