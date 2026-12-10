package main

import (
	"crypto/ed25519"
	"crypto/rand"
	"encoding/base64"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/AFK-surf/zan/updater/internal/client"
	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/tree"
	"github.com/AFK-surf/zan/updater/internal/winres"
)

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: zan-release-tool <keygen|shell-pack|tree-hash|delta|apply-delta|extract-archive|verify-envelope|build-manifest|winres> [flags]")
		os.Exit(2)
	}
	sub := os.Args[1]
	args := os.Args[2:]
	var err error
	switch sub {
	case "keygen":
		err = cmdKeygen(args)
	case "shell-pack":
		err = cmdShellPack(args)
	case "tree-hash":
		err = cmdTreeHash(args)
	case "delta":
		err = cmdDelta(args)
	case "apply-delta":
		err = cmdApplyDelta(args)
	case "extract-archive":
		err = cmdExtractArchive(args)
	case "verify-envelope":
		err = cmdVerifyEnvelope(args)
	case "build-manifest":
		err = cmdBuildManifest(args)
	case "winres":
		err = cmdWinRes(args)
	default:
		fmt.Fprintf(os.Stderr, "unknown subcommand %q\n", sub)
		os.Exit(2)
	}
	if err != nil {
		fmt.Fprintf(os.Stderr, "zan-release-tool %s: %v\n", sub, err)
		os.Exit(1)
	}
}

// cmdWinRes writes the icon + VERSIONINFO object that `go build` links into
// one of Zan's Windows executables. scripts/release/win-go-build.mjs runs it in
// a throwaway copy of this module, never in the checkout.
func cmdWinRes(args []string) error {
	fs := flag.NewFlagSet("winres", flag.ExitOnError)
	pkgDir := fs.String("pkg-dir", "", "Go main package directory to write the resource object into")
	icoPath := fs.String("ico", "", "Path to zan.ico")
	version := fs.String("version", "", "Zan version (semver)")
	description := fs.String("description", "", "FileDescription shown by Explorer and Task Manager")
	filename := fs.String("filename", "", "OriginalFilename, e.g. ZanLauncher.exe")
	_ = fs.Parse(args)
	if *pkgDir == "" || *icoPath == "" {
		return errors.New("--pkg-dir and --ico are required")
	}
	ico, err := os.ReadFile(*icoPath)
	if err != nil {
		return err
	}
	syso, err := winres.BuildSyso(ico, winres.VersionInfo{
		Version:          *version,
		FileDescription:  *description,
		ProductName:      "Zan",
		CompanyName:      "AFK-surf",
		LegalCopyright:   "Copyright AFK-surf contributors",
		OriginalFilename: *filename,
	})
	if err != nil {
		return err
	}
	return os.WriteFile(filepath.Join(*pkgDir, winres.SysoName), syso, 0o644)
}

func cmdKeygen(args []string) error {
	fs := flag.NewFlagSet("keygen", flag.ExitOnError)
	keyID := fs.String("key-id", "zan-rel-2026-01", "Key identifier")
	outPriv := fs.String("out-priv", "", "Output path for base64 Ed25519 private key (0600)")
	_ = fs.Parse(args)
	if *outPriv == "" {
		return errors.New("--out-priv is required")
	}
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(*outPriv), 0o700); err != nil {
		return err
	}
	privB64 := base64.StdEncoding.EncodeToString(priv) + "\n"
	if err := os.WriteFile(*outPriv, []byte(privB64), 0o600); err != nil {
		return err
	}
	out := map[string]string{
		"keyId":     *keyID,
		"publicKey": base64.StdEncoding.EncodeToString(pub),
		"privPath":  *outPriv,
	}
	enc, _ := json.MarshalIndent(out, "", "  ")
	fmt.Println(string(enc))
	return nil
}

func cmdShellPack(args []string) error {
	fs := flag.NewFlagSet("shell-pack", flag.ExitOnError)
	shellDir := fs.String("shell-dir", "", "Path to shell/public")
	outPath := fs.String("out", "", "Output zan-shell-<ver>.tar.gz path")
	_ = fs.Parse(args)
	if *shellDir == "" || *outPath == "" {
		return errors.New("--shell-dir and --out are required")
	}
	sha, sz, err := tree.PackShellTarGz(*shellDir, *outPath)
	if err != nil {
		return err
	}
	res := map[string]any{"path": *outPath, "sha256": sha, "size": sz}
	enc, _ := json.MarshalIndent(res, "", "  ")
	fmt.Println(string(enc))
	return nil
}

func cmdTreeHash(args []string) error {
	fs := flag.NewFlagSet("tree-hash", flag.ExitOnError)
	dir := fs.String("dir", "", "Bundle root directory")
	plat := fs.String("platform", "", "Target platform (e.g. darwin-arm64 or win32-x64)")
	_ = fs.Parse(args)
	if *dir == "" {
		return errors.New("--dir is required")
	}
	var (
		h   string
		err error
	)
	if *plat != "" {
		h, err = tree.HashDirForPlatform(*dir, *plat)
	} else {
		h, err = tree.HashDir(*dir)
	}
	if err != nil {
		return err
	}
	fmt.Println(h)
	return nil
}

func cmdDelta(args []string) error {
	fs := flag.NewFlagSet("delta", flag.ExitOnError)
	oldDir := fs.String("old-dir", "", "Base version bundle directory")
	newDir := fs.String("new-dir", "", "Target version bundle directory")
	plat := fs.String("platform", "", "Platform (darwin-arm64 or win32-x64)")
	fromVer := fs.String("from-version", "", "Base version")
	toVer := fs.String("to-version", "", "Target version")
	outPath := fs.String("out", "", "Output .zdelta path")
	_ = fs.Parse(args)
	if *oldDir == "" || *newDir == "" || *plat == "" || *fromVer == "" || *toVer == "" || *outPath == "" {
		return errors.New("all flags (--old-dir, --new-dir, --platform, --from-version, --to-version, --out) are required")
	}
	stats, err := delta.BuildDelta(*oldDir, *newDir, *plat, *fromVer, *toVer, *outPath)
	if err != nil {
		return err
	}
	enc, _ := json.MarshalIndent(stats, "", "  ")
	fmt.Println(string(enc))
	return nil
}

func cmdApplyDelta(args []string) error {
	fs := flag.NewFlagSet("apply-delta", flag.ExitOnError)
	oldDir := fs.String("old-dir", "", "Base version bundle directory")
	deltaPath := fs.String("delta", "", "Path to .zdelta file")
	dstDir := fs.String("out-dir", "", "Destination reconstructed bundle directory")
	expectedSHA := fs.String("expected-tree-sha256", "", "Optional expected toTreeSha256")
	_ = fs.Parse(args)
	if *oldDir == "" || *deltaPath == "" || *dstDir == "" {
		return errors.New("--old-dir, --delta, and --out-dir are required")
	}
	t0 := time.Now()
	dm, err := delta.ApplyDelta(*oldDir, *deltaPath, *dstDir, *expectedSHA)
	if err != nil {
		return err
	}
	res := map[string]any{
		"toTreeSha256": dm.ToTreeSHA256,
		"elapsedSec":   time.Since(t0).Seconds(),
	}
	enc, _ := json.MarshalIndent(res, "", "  ")
	fmt.Println(string(enc))
	return nil
}

func cmdExtractArchive(args []string) error {
	fs := flag.NewFlagSet("extract-archive", flag.ExitOnError)
	archivePath := fs.String("archive", "", "Path to .tar.gz or .zip bundle archive")
	outDir := fs.String("out-dir", "", "Destination directory")
	_ = fs.Parse(args)
	if *archivePath == "" || *outDir == "" {
		return errors.New("--archive and --out-dir are required")
	}
	if strings.HasSuffix(*archivePath, ".tar.gz") {
		return client.ExtractTarGzBundle(*archivePath, *outDir)
	}
	if strings.HasSuffix(*archivePath, ".zip") {
		return client.ExtractZipBundle(*archivePath, *outDir)
	}
	return fmt.Errorf("unsupported archive format: %s", *archivePath)
}

func cmdVerifyEnvelope(args []string) error {
	fs := flag.NewFlagSet("verify-envelope", flag.ExitOnError)
	inPath := fs.String("in", "", "Path to signed envelope JSON (latest.json or manifest.json)")
	allowExpired := fs.Bool("allow-expired", false, "Allow expired manifest (for TTL renewal verification only)")
	_ = fs.Parse(args)
	if *inPath == "" {
		return errors.New("--in is required")
	}
	raw, err := os.ReadFile(*inPath)
	if err != nil {
		return err
	}
	pinned, err := keys.DefaultKeys()
	if err != nil {
		return err
	}
	vr, err := manifest.VerifyEnvelopeWithOptions(raw, pinned, manifest.Watermark{}, time.Now().UTC(), manifest.VerifyOptions{
		AllowExpired: *allowExpired,
	})
	if err != nil {
		return err
	}
	// Output the cryptographically verified raw manifest JSON to stdout.
	fmt.Println(string(vr.RawBytes))
	return nil
}

func cmdBuildManifest(args []string) error {
	fs := flag.NewFlagSet("build-manifest", flag.ExitOnError)
	inManifest := fs.String("in", "", "Input unsigned Manifest JSON path")
	prevEnvelope := fs.String("prev-envelope", "", "Optional current live latest.json envelope to enforce monotonic version > prev")
	keyID := fs.String("key-id", "zan-rel-2026-01", "Signing keyId")
	privKeyFile := fs.String("priv-key-file", "", "Path to base64 Ed25519 private key file")
	privKeyEnv := fs.String("priv-key-env", "ZAN_UPDATE_SIGNING_KEY", "Env var holding base64 Ed25519 private key")
	ttlDays := fs.Int("ttl-days", 30, "Manifest expiration TTL in days")
	allowSameVersion := fs.Bool("allow-same-version", false, "Allow re-signing same version (for TTL refresh or kill-switch)")
	outPath := fs.String("out", "", "Output signed latest.json envelope path")
	_ = fs.Parse(args)

	if *inManifest == "" || *outPath == "" {
		return errors.New("--in and --out are required")
	}
	rawIn, err := os.ReadFile(*inManifest)
	if err != nil {
		return err
	}
	var m manifest.Manifest
	if err := json.Unmarshal(rawIn, &m); err != nil {
		return err
	}
	// Preserve explicit rolloutPercent: 0 (P2); only default to 100 when omitted from JSON.
	var rawMap map[string]json.RawMessage
	_ = json.Unmarshal(rawIn, &rawMap)
	if _, hasRollout := rawMap["rolloutPercent"]; !hasRollout {
		m.RolloutPercent = 100
	}
	now := time.Now().UTC()
	if m.SchemaVersion == 0 {
		m.SchemaVersion = manifest.SchemaVersion
	}
	if m.Channel == "" {
		m.Channel = manifest.ChannelStable
	}
	if m.PublishedAt == "" {
		m.PublishedAt = now.Format(time.RFC3339)
	}
	if m.ExpiresAt == "" {
		m.ExpiresAt = now.Add(time.Duration(*ttlDays) * 24 * time.Hour).Format(time.RFC3339)
	}

	// P1-2: Guard against accidentally rolling back live latest.json when re-running old tags.
	if *prevEnvelope != "" {
		if prevRaw, err := os.ReadFile(*prevEnvelope); err == nil {
			var pe manifest.Envelope
			if json.Unmarshal(prevRaw, &pe) == nil && pe.Signed != "" {
				if dec, err := base64.StdEncoding.DecodeString(pe.Signed); err == nil {
					var pm manifest.Manifest
					if json.Unmarshal(dec, &pm) == nil && pm.Version != "" {
						cmp, err := manifest.CompareSemver(m.Version, pm.Version)
						if err != nil {
							return err
						}
						if cmp < 0 || (cmp == 0 && !*allowSameVersion) {
							return fmt.Errorf("refusing to publish version %s <= current live version %s", m.Version, pm.Version)
						}
					}
				}
			}
		}
	}

	priv, err := loadPrivateKey(*privKeyFile, *privKeyEnv)
	if err != nil {
		return err
	}

	_, envBytes, err := manifest.BuildEnvelope(&m, map[string]ed25519.PrivateKey{*keyID: priv})
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(*outPath), 0o755); err != nil {
		return err
	}
	return os.WriteFile(*outPath, envBytes, 0o644)
}

func loadPrivateKey(filePath, envName string) (ed25519.PrivateKey, error) {
	var rawB64 string
	if filePath != "" {
		b, err := os.ReadFile(filePath)
		if err != nil {
			return nil, err
		}
		rawB64 = strings.TrimSpace(string(b))
	} else if envName != "" {
		rawB64 = strings.TrimSpace(os.Getenv(envName))
	}
	if rawB64 == "" {
		return nil, errors.New("missing signing private key (--priv-key-file or env var)")
	}
	raw, err := base64.StdEncoding.DecodeString(rawB64)
	if err != nil {
		return nil, fmt.Errorf("decode signing private key: %w", err)
	}
	if len(raw) == ed25519.SeedSize {
		return ed25519.NewKeyFromSeed(raw), nil
	}
	if len(raw) == ed25519.PrivateKeySize {
		return ed25519.PrivateKey(raw), nil
	}
	return nil, fmt.Errorf("invalid Ed25519 private key length: %d", len(raw))
}
