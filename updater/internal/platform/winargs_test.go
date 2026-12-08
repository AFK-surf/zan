package platform

import (
	"strings"
	"testing"
)

func TestWindowsCommandLine_SingleArgumentVerbatimForwarding(t *testing.T) {
	// P0-3 adversarial cases: quotes, escaped quotes, injected flags, %22, spaces,
	// trailing backslashes, and Unicode URLs MUST pass through byte-for-byte after --single-argument.
	adversarialTails := []string{
		`--single-argument https://example.com/?q=" --renderer-cmd-prefix=calc.exe`,
		`--single-argument https://example.com/?q=\" --gpu-launcher=evil`,
		`--single-argument https://example.com/?a=%22&b=hello world`,
		`--single-argument C:\Users\Test User\file with spaces\`,
		`--single-argument https://example.com/路径/测试?name="赞 浏览器"`,
	}

	for _, tail := range adversarialTails {
		raw := `"C:\Users\Alice\AppData\Local\Programs\Zan\ZanLauncher.exe" --profile-directory="Default" ` + tail
		before, gotTail := SplitWindowsCommandLine(raw)
		if gotTail != tail {
			t.Fatalf("tail mutated:\ngot:  %q\nwant: %q", gotTail, tail)
		}
		if len(before) != 1 || before[0] != "--profile-directory=Default" {
			t.Fatalf("unexpected beforeArgs: %#v", before)
		}

		cmdLine := BuildWindowsChromeCmdLine(
			`C:\Users\Alice\AppData\Local\Programs\Zan\app-0.3.1\chrome.exe`,
			`C:\Users\Alice\AppData\Local\Zan\User Data\shell-runtime`,
			`C:\Users\Alice\AppData\Local\Zan\User Data`,
			raw,
		)
		if !strings.HasSuffix(cmdLine, " "+tail) {
			t.Fatalf("final CreateProcessW CmdLine did not preserve verbatim tail:\n%s", cmdLine)
		}
		if !strings.Contains(cmdLine, `--zan-shell-dir=`) || !strings.Contains(cmdLine, `--user-data-dir=`) {
			t.Fatalf("missing injected default flags in CmdLine:\n%s", cmdLine)
		}
	}

	// Ensure a quoted "--single-argument" inside a regular flag value is NOT mistaken for the boundary.
	rawQuoted := `ZanLauncher.exe --custom="--single-argument" --single-argument https://zan.test/`
	before, gotTail := SplitWindowsCommandLine(rawQuoted)
	if len(before) != 1 || before[0] != "--custom=--single-argument" {
		t.Fatalf("unexpected beforeArgs for quoted flag: %#v", before)
	}
	if gotTail != "--single-argument https://zan.test/" {
		t.Fatalf("unexpected tail: %q", gotTail)
	}

	// Ensure user-provided --user-data-dir before --single-argument is NOT duplicated.
	rawCustomUD := `ZanLauncher.exe --user-data-dir="D:\My Data" --single-argument https://example.com/`
	cmdCustom := BuildWindowsChromeCmdLine(
		`C:\Zan\app-0.3.1\chrome.exe`,
		`D:\My Data\shell-runtime`,
		`C:\Default\User Data`,
		rawCustomUD,
	)
	if strings.Count(cmdCustom, "--user-data-dir=") != 1 || !strings.Contains(cmdCustom, `D:\My Data`) {
		t.Fatalf("expected single user-provided --user-data-dir, got:\n%s", cmdCustom)
	}

	// Native GPU mode (no bundled zan-shell directory): omit --zan-shell-dir while keeping
	// --user-data-dir and verbatim --single-argument forwarding.
	cmdNative := BuildWindowsChromeCmdLine(
		`C:\Zan\app-0.3.4\chrome.exe`,
		"",
		`C:\Default\User Data`,
		`ZanLauncher.exe --single-argument https://example.com/?a=1&b=2`,
	)
	if strings.Contains(cmdNative, "--zan-shell-dir") {
		t.Fatalf("native GPU launch must omit --zan-shell-dir, got:\n%s", cmdNative)
	}
	if !strings.Contains(cmdNative, `"--user-data-dir=C:\Default\User Data"`) {
		t.Fatalf("native GPU launch missing --user-data-dir:\n%s", cmdNative)
	}
	if !strings.HasSuffix(cmdNative, " --single-argument https://example.com/?a=1&b=2") {
		t.Fatalf("native GPU launch mutated --single-argument tail:\n%s", cmdNative)
	}
}
