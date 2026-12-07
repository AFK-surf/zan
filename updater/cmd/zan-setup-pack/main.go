package main

import (
	"flag"
	"fmt"
	"os"

	"github.com/AFK-surf/zan/updater/internal/installer"
)

func main() {
	stubPath := flag.String("stub", "", "path to compiled zan-setup.exe stub binary")
	uiPath := flag.String("ui", "", "optional path to compiled Pion+Invar zan-setup-ui.exe")
	srcDir := flag.String("src", "", "staged Zan application directory to pack")
	version := flag.String("version", "", "semantic version string (e.g. 0.3.4)")
	outPath := flag.String("out", "", "output single-file installer path")
	flag.Parse()

	if *stubPath == "" || *srcDir == "" || *version == "" || *outPath == "" {
		fmt.Fprintln(os.Stderr, "usage: zan-setup-pack --stub <exe> [--ui <ui.exe>] --src <dir> --version <ver> --out <out.exe>")
		os.Exit(2)
	}

	tr, err := installer.PackSFX(*stubPath, *uiPath, *srcDir, *version, *outPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "zan-setup-pack failed: %v\n", err)
		os.Exit(1)
	}
	fmt.Printf("Packed %s (version=%s, ui=%d bytes, payload=%d -> %d bytes, sha256=%x)\n",
		*outPath, tr.Version, tr.UISize, tr.UncompressedSize, tr.PayloadSize, tr.PayloadSHA256)
}
