package main

import (
	"strconv"
	"strings"
)

type setupOptions struct {
	Silent         bool
	InstallPipe    bool
	Uninstall      bool
	NoLaunch       bool
	NoDesktop      bool
	DefaultBrowser bool
	InstallDir     string
	UninstDir      string
	CleanupSelf    bool
	ParentPID      int
	CleanupTarget  string
	CleanupDir     string
	CleanupToken   string
}

// parseSetupArgs parses both NSIS-compatible flags (/S, /D=..., _?=...) and
// modern flags (--silent, --uninstall, --dir=..., --no-launch).
// Following NSIS convention, /D=... consumes the remainder of the raw command
// line when provided via rawCmdLine so unquoted paths containing spaces work.
func parseSetupArgs(args []string, rawCmdLine string) setupOptions {
	var opts setupOptions
	for i := 0; i < len(args); i++ {
		a := args[i]
		upper := strings.ToUpper(a)
		switch {
		case upper == "/S" || upper == "--SILENT":
			opts.Silent = true
		case upper == "--INSTALL-PIPE":
			opts.InstallPipe = true
		case upper == "--UNINSTALL" || upper == "/UNINSTALL":
			opts.Uninstall = true
		case upper == "--NO-LAUNCH":
			opts.NoLaunch = true
		case upper == "--NO-DESKTOP":
			opts.NoDesktop = true
		case upper == "--DEFAULT-BROWSER":
			opts.DefaultBrowser = true
		case upper == "--CLEANUP-SELF":
			opts.CleanupSelf = true
		case strings.HasPrefix(upper, "--PARENT-PID="):
			if pid, err := strconv.Atoi(a[len("--parent-pid="):]); err == nil && pid > 0 {
				opts.ParentPID = pid
			}
		case strings.HasPrefix(upper, "--CLEANUP-TARGET="):
			opts.CleanupTarget = strings.Trim(a[len("--cleanup-target="):], `"`)
		case strings.HasPrefix(upper, "--CLEANUP-DIR="):
			opts.CleanupDir = strings.Trim(a[len("--cleanup-dir="):], `"`)
		case strings.HasPrefix(upper, "--CLEANUP-TOKEN="):
			opts.CleanupToken = strings.Trim(a[len("--cleanup-token="):], `"`)
		case strings.HasPrefix(upper, "/D="):
			opts.InstallDir = strings.Trim(a[3:], `"`)
		case strings.HasPrefix(upper, "--DIR="):
			opts.InstallDir = strings.Trim(a[6:], `"`)
		case upper == "--DIR" && i+1 < len(args):
			i++
			opts.InstallDir = strings.Trim(args[i], `"`)
		case strings.HasPrefix(upper, "_?="):
			opts.UninstDir = strings.Trim(a[3:], `"`)
			opts.Uninstall = true
		}
	}
	// Preserve NSIS /D=<path with spaces> rule from raw command line if present.
	if rawCmdLine != "" {
		upperRaw := strings.ToUpper(rawCmdLine)
		if idx := strings.Index(upperRaw, " /D="); idx >= 0 {
			tail := strings.TrimSpace(rawCmdLine[idx+4:])
			tail = strings.Trim(tail, `"`)
			if tail != "" {
				opts.InstallDir = tail
			}
		}
		if idx := strings.Index(upperRaw, " _?="); idx >= 0 {
			tail := strings.TrimSpace(rawCmdLine[idx+4:])
			tail = strings.Trim(tail, `"`)
			if tail != "" {
				opts.UninstDir = tail
				opts.Uninstall = true
			}
		}
	}
	return opts
}
