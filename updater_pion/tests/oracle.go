// Built inside a scratch copy of the Go module. Use only ephemeral test
// pins, since zan-release-tool verify-envelope takes production keys only.
package main

import (
	"archive/tar"
	"encoding/base64"
	"encoding/json"
	"os"
	"time"

	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/klauspost/compress/zstd"
)

func check(err error) {
	if err != nil {
		panic(err)
	}
}

func main() {
	if os.Args[1] == "inspect" {
		f, err := os.Open(os.Args[2])
		check(err)
		defer f.Close()
		z, err := zstd.NewReader(f)
		check(err)
		defer z.Close()
		tr := tar.NewReader(z)
		h, err := tr.Next()
		check(err)
		if h.Name != "delta-manifest.json" {
			panic(h.Name)
		}
		var dm delta.DeltaManifest
		check(json.NewDecoder(tr).Decode(&dm))
		check(json.NewEncoder(os.Stdout).Encode(dm))
		return
	}
	pk, err := base64.StdEncoding.DecodeString(os.Args[1])
	check(err)
	pins := []keys.PinnedKey{{ID: "fixture", Role: keys.RoleRelease, PublicKey: pk}}
	raw, err := os.ReadFile(os.Args[2])
	check(err)
	result, err := manifest.VerifyEnvelope(raw, pins, manifest.Watermark{}, time.Now())
	check(err)
	_, err = os.Stdout.Write(result.RawBytes)
	check(err)
}
