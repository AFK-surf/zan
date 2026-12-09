package main

import "testing"

func TestParseSetupArgs(t *testing.T) {
	o1 := parseSetupArgs([]string{"/S", "/D=D:\\a\\_temp\\zan-smoke"}, `Zan-Setup.exe /S /D=D:\a\_temp\zan-smoke`)
	if !o1.Silent || o1.Uninstall || o1.InstallDir != `D:\a\_temp\zan-smoke` {
		t.Fatalf("unexpected o1: %+v", o1)
	}

	// NSIS /D= unquoted path with spaces at end of command line
	o2 := parseSetupArgs([]string{"/S", "/D=C:\\My", "Apps\\Zan"}, `Zan-Setup.exe /S /D=C:\My Apps\Zan`)
	if !o2.Silent || o2.InstallDir != `C:\My Apps\Zan` {
		t.Fatalf("unexpected o2: %+v", o2)
	}

	// Uninstall with _?=
	o3 := parseSetupArgs([]string{"/S", "_?=D:\\a\\_temp\\zan-smoke"}, `Uninstall.exe /S _?=D:\a\_temp\zan-smoke`)
	if !o3.Silent || !o3.Uninstall || o3.UninstDir != `D:\a\_temp\zan-smoke` {
		t.Fatalf("unexpected o3: %+v", o3)
	}

	// Explicit --uninstall --no-launch
	o4 := parseSetupArgs([]string{"--uninstall", "--no-launch"}, "")
	if !o4.Uninstall || !o4.NoLaunch || o4.Silent {
		t.Fatalf("unexpected o4: %+v", o4)
	}

	// Pipe mode invoked by Pion + Invar GPU UI
	o5 := parseSetupArgs([]string{"--install-pipe", "--dir=C:\\Users\\lin\\AppData\\Local\\Zan", "--no-desktop", "--default-browser"}, "")
	if !o5.InstallPipe || !o5.NoDesktop || !o5.DefaultBrowser || o5.InstallDir != `C:\Users\lin\AppData\Local\Zan` {
		t.Fatalf("unexpected o5: %+v", o5)
	}

	// Native self-delete cleanup helper mode (zero PowerShell)
	o6 := parseSetupArgs([]string{
		"--cleanup-self",
		"--parent-pid=4242",
		`--cleanup-target=C:\My Apps\Zan\Uninstall.exe`,
		`--cleanup-dir=C:\My Apps\Zan`,
		"--cleanup-token=abcdef0123456789",
	}, "")
	if !o6.CleanupSelf || o6.ParentPID != 4242 || o6.CleanupTarget != `C:\My Apps\Zan\Uninstall.exe` || o6.CleanupDir != `C:\My Apps\Zan` || o6.CleanupToken != "abcdef0123456789" {
		t.Fatalf("unexpected o6: %+v", o6)
	}
}
