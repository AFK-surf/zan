package platform

import (
	"strings"
	"unicode"
)

// SplitWindowsCommandLine splits a raw Win32 GetCommandLineW() string into:
//   - beforeArgs: parsed argv tokens AFTER argv[0] and STRICTLY BEFORE any `--single-argument`
//   - singleArgTail: the EXACT verbatim byte-for-byte substring starting at `--single-argument`
//     (empty if `--single-argument` did not appear as an unquoted token)
//
// Per P0-3, Chromium relies on `--single-argument <raw>` to prevent quote/flag injection from
// OS URL/file associations. ZanLauncher.exe MUST NEVER parse and re-quote anything after
// `--single-argument`; it appends singleArgTail verbatim to the target CreateProcessW command line.
func SplitWindowsCommandLine(rawCmdLine string) (beforeArgs []string, singleArgTail string) {
	i := skipSpaces(rawCmdLine, 0)
	// Skip argv[0] using Windows CommandLineToArgvW quoting rules.
	_, i = nextWinToken(rawCmdLine, i)

	for {
		i = skipSpaces(rawCmdLine, i)
		if i >= len(rawCmdLine) {
			return beforeArgs, ""
		}
		tokenStart := i
		tok, nextIdx := nextWinToken(rawCmdLine, i)
		// Only recognize unquoted `--single-argument` as the Chromium boundary marker.
		rawTok := rawCmdLine[tokenStart:nextIdx]
		if tok == "--single-argument" && rawTok == "--single-argument" {
			return beforeArgs, rawCmdLine[tokenStart:]
		}
		beforeArgs = append(beforeArgs, tok)
		i = nextIdx
	}
}

// BuildWindowsChromeCmdLine constructs the full CreateProcessW command line for chrome.exe:
// quotes exePath, injects default --zan-shell-dir, --user-data-dir, and --no-first-run
// (unless already supplied or overridden with --force-first-run in beforeArgs), re-quotes
// beforeArgs safely, and appends singleArgTail VERBATIM.
func BuildWindowsChromeCmdLine(chromeExe, shellDir, userDataDir string, rawLauncherCmdLine string) string {
	beforeArgs, singleArgTail := SplitWindowsCommandLine(rawLauncherCmdLine)

	hasShell := hasArgPrefix(beforeArgs, "--zan-shell-dir")
	hasUserData := hasArgPrefix(beforeArgs, "--user-data-dir")
	hasNoFirstRun := hasArgPrefix(beforeArgs, "--no-first-run")
	hasForceFirstRun := hasArgPrefix(beforeArgs, "--force-first-run")

	var b strings.Builder
	b.WriteString(QuoteWindowsArg(chromeExe))
	if !hasShell && shellDir != "" {
		b.WriteByte(' ')
		b.WriteString(QuoteWindowsArg("--zan-shell-dir=" + shellDir))
	}
	if !hasUserData && userDataDir != "" {
		b.WriteByte(' ')
		b.WriteString(QuoteWindowsArg("--user-data-dir=" + userDataDir))
	}
	if !hasNoFirstRun && !hasForceFirstRun {
		b.WriteByte(' ')
		b.WriteString("--no-first-run")
	}
	for _, arg := range beforeArgs {
		b.WriteByte(' ')
		b.WriteString(QuoteWindowsArg(arg))
	}
	if singleArgTail != "" {
		b.WriteByte(' ')
		b.WriteString(singleArgTail)
	}
	return b.String()
}

// ExtractUserDataDir returns the explicit --user-data-dir=<path> value appearing
// strictly before `--` (end-of-flags separator), matching Chromium's base::CommandLine
// `=` switch syntax, or defaultDir if absent.
func ExtractUserDataDir(beforeArgs []string, defaultDir string) string {
	for _, a := range beforeArgs {
		if a == "--" {
			break
		}
		if strings.HasPrefix(a, "--user-data-dir=") {
			return strings.TrimPrefix(a, "--user-data-dir=")
		}
	}
	return defaultDir
}

func hasArgPrefix(args []string, prefix string) bool {
	for _, a := range args {
		if a == "--" {
			return false
		}
		if a == prefix || strings.HasPrefix(a, prefix+"=") {
			return true
		}
	}
	return false
}

// QuoteWindowsArg quotes a single argument following Microsoft C runtime / CommandLineToArgvW rules.
func QuoteWindowsArg(arg string) string {
	if arg == "" {
		return `""`
	}
	needsQuote := false
	for _, r := range arg {
		if r == ' ' || r == '\t' || r == '"' || r == '\n' || r == '\v' {
			needsQuote = true
			break
		}
	}
	if !needsQuote {
		return arg
	}
	var b strings.Builder
	b.WriteByte('"')
	backslashes := 0
	for i := 0; i < len(arg); i++ {
		c := arg[i]
		if c == '\\' {
			backslashes++
			continue
		}
		if c == '"' {
			// Double all pending backslashes, then escape the quote.
			for j := 0; j < backslashes*2; j++ {
				b.WriteByte('\\')
			}
			b.WriteString(`\"`)
			backslashes = 0
			continue
		}
		for j := 0; j < backslashes; j++ {
			b.WriteByte('\\')
		}
		backslashes = 0
		b.WriteByte(c)
	}
	// Double trailing backslashes before the closing quote.
	for j := 0; j < backslashes*2; j++ {
		b.WriteByte('\\')
	}
	b.WriteByte('"')
	return b.String()
}

func skipSpaces(s string, i int) int {
	for i < len(s) {
		r := rune(s[i])
		if r != ' ' && r != '\t' && !unicode.IsSpace(r) {
			break
		}
		i++
	}
	return i
}

// nextWinToken parses one Win32 CommandLineToArgvW token starting at index i.
func nextWinToken(s string, i int) (string, int) {
	var out strings.Builder
	inQuotes := false
	for i < len(s) {
		c := s[i]
		if !inQuotes && (c == ' ' || c == '\t') {
			break
		}
		if c == '\\' {
			bs := 0
			for i < len(s) && s[i] == '\\' {
				bs++
				i++
			}
			if i < len(s) && s[i] == '"' {
				for j := 0; j < bs/2; j++ {
					out.WriteByte('\\')
				}
				if bs%2 == 1 {
					out.WriteByte('"')
					i++
				} else {
					inQuotes = !inQuotes
					i++
				}
			} else {
				for j := 0; j < bs; j++ {
					out.WriteByte('\\')
				}
			}
			continue
		}
		if c == '"' {
			// Doubled "" inside quotes produces a literal quote.
			if inQuotes && i+1 < len(s) && s[i+1] == '"' {
				out.WriteByte('"')
				i += 2
				continue
			}
			inQuotes = !inQuotes
			i++
			continue
		}
		out.WriteByte(c)
		i++
	}
	return out.String(), i
}
