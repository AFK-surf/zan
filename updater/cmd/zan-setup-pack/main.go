package main

import (
	"flag"
	"fmt"
	"os"

	"github.com/AFK-surf/zan/updater/internal/installer"
)

func main() {
	stubPath := flag.String("stub", "", "path to compiled, unsigned zan-setup.exe stub binary")
	uiPath := flag.String("ui", "", "optional path to compiled Pion+Invar zan-setup-ui.exe")
	uninstallerPath := flag.String("uninstaller", "", "optional complete Uninstall.exe to ship in the payload (required for an installer that will be signed)")
	srcDir := flag.String("src", "", "staged Zan application directory to pack")
	version := flag.String("version", "", "semantic version string (e.g. 0.3.4)")
	outPath := flag.String("out", "", "output single-file installer path")
	verifyPath := flag.String("verify", "", "re-read this packed (and possibly signed) installer instead of packing one")
	requireSignature := flag.Bool("require-signature", false, "with --verify: fail unless the installer and its Uninstall.exe carry an Authenticode signature")
	flag.Parse()

	if *verifyPath != "" {
		if err := verify(*verifyPath, *version, *requireSignature); err != nil {
			fmt.Fprintf(os.Stderr, "zan-setup-pack --verify %s failed: %v\n", *verifyPath, err)
			os.Exit(1)
		}
		return
	}

	if *stubPath == "" || *srcDir == "" || *version == "" || *outPath == "" {
		fmt.Fprintln(os.Stderr, "usage: zan-setup-pack --stub <exe> [--ui <ui.exe>] [--uninstaller <exe>] --src <dir> --version <ver> --out <out.exe>")
		fmt.Fprintln(os.Stderr, "       zan-setup-pack --verify <out.exe> [--version <ver>] [--require-signature]")
		os.Exit(2)
	}

	tr, err := installer.PackSFXWithUninstaller(*stubPath, *uiPath, *uninstallerPath, *srcDir, *version, *outPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "zan-setup-pack failed: %v\n", err)
		os.Exit(1)
	}
	fmt.Printf("Packed %s (version=%s, ui=%d bytes, payload=%d -> %d bytes, sha256=%x)\n",
		*outPath, tr.Version, tr.UISize, tr.UncompressedSize, tr.PayloadSize, tr.PayloadSHA256)
}

func verify(path, wantVersion string, requireSignature bool) error {
	rep, err := installer.VerifySFX(path)
	if err != nil {
		return err
	}
	if wantVersion != "" && rep.Trailer.Version != wantVersion {
		return fmt.Errorf("installer is version %s, expected %s", rep.Trailer.Version, wantVersion)
	}
	// VerifySFX already refuses a signed installer without a signed Uninstall.exe.
	if requireSignature && !rep.Signed {
		return fmt.Errorf("installer carries no Authenticode signature")
	}
	uninstaller := "the stub, cut out at install time"
	if rep.OwnUninstaller {
		uninstaller = "the payload's own signed file"
	}
	fmt.Printf("Verified %s (version=%s, signed=%t, Uninstall.exe=%s, ui=%d bytes, payload=%d bytes)\n",
		path, rep.Trailer.Version, rep.Signed, uninstaller, rep.Trailer.UISize, rep.Trailer.UncompressedSize)
	return nil
}
