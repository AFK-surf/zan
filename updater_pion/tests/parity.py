"""Offline test only. Build the pinned Pion package and the unchanged Go CLI."""
import base64
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import random
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def run(*args, cwd=ROOT, reject=False):
    p = subprocess.run(args, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=90)
    if reject:
        if p.returncode != 1:
            raise AssertionError((args[1], p.returncode, p.stderr))
    elif p.returncode:
        raise AssertionError((args[1], p.returncode, p.stderr))
    return p.stdout


def tree(root, win):
    files = {}
    for name in root.rglob("*"):
        if name.is_symlink():
            value = ("link", os.readlink(name))
        elif name.is_dir():
            value = ("dir",)
        else:
            value = ("file", not win and bool(name.stat().st_mode & 0o111), name.read_bytes())
        files[str(name.relative_to(root))] = value
    return files


def fixture(old, new):
    data = random.Random(458).randbytes(131072)
    for d in old, new:
        (d / "中").mkdir(parents=True)
        (d / "empty").mkdir()
        (d / "中/empty").touch()
        (d / "same").write_bytes(b"\x00\xff")
        (d / "bin").write_bytes(data)
        (d / "shift").write_bytes(data)
    (old / "deleted").write_bytes(b"gone")
    (old / "old-name").write_bytes(b"moved")
    (new / "new-name").write_bytes(b"moved")
    (new / "中/added").write_bytes(b"\x00\x01\xfe\xff")
    (new / "bin").write_bytes(data[:100] + b"EDIT" + data[104:])
    (new / "bin").chmod(0o755)
    (new / "shift").write_bytes(data[70000:] + b"insertion" + data[:70000])
    (new / "current").symlink_to("中/added")


def check_delta(d, platform):
    win = platform.startswith("win")
    old, new = d / "old", d / "new"
    hashes = []
    for folder in old, new:
        args = ["tree-hash", "--dir", folder, "--platform", platform]
        digest = run(go, *args).strip().decode()
        assert len(digest) == 64 and run(pion, *args).strip().decode() == digest
        hashes.append(digest)
    print(platform, "treeSha256", *hashes, flush=True)
    results = []
    for label, writer, reader in [("Go->Pion", go, pion), ("Pion->Go", pion, go)]:
        out = d / (platform + label)
        path = out.with_suffix(".zdelta")
        run(writer, "delta", "--old-dir", old, "--new-dir", new, "--platform", platform,
            "--from-version", "1.0.0", "--to-version", "1.0.1", "--out", path)
        dm = json.loads(run(oracle, "inspect", path))
        assert [dm["fromTreeSha256"], dm["toTreeSha256"]] == hashes
        ops = {e["path"]: e["op"] for e in dm["entries"]}
        assert set(ops.values()) == {"copy", "add", "patch", "symlink", "dir"}
        assert ops["bin"] == "patch" and ops["new-name"] == "copy"
        args = ["apply-delta", "--old-dir", old, "--delta", path, "--out-dir", out,
                "--expected-tree-sha256", hashes[1]]
        if reader == pion:
            args += ["--platform", platform]
            bad = list(args)
            bad[bad.index(hashes[1])] = "0" * 64
            run(reader, *bad, reject=True)
            assert not out.exists()
            (old / "deleted").write_bytes(b"wrong")
            run(reader, *args, reject=True)
            (old / "deleted").write_bytes(b"gone")
            assert not out.exists()
        run(reader, *args)
        assert tree(out, win) == tree(new, win)
        if reader == pion:
            run(reader, *args, reject=True)
            assert tree(out, win) == tree(new, win) and not list(d.glob(".zan-*"))
        print(label, platform, "match", len(ops), "entries", path.stat().st_size,
              "bytes", "shift=" + ops["shift"], flush=True)
        results.append(path)
    return hashes, results


def check_feed(d, hashes, patch, generator):
    secret = d / "test-key"
    key = json.loads(run(generator, "keygen", "--key-id", "fixture", "--out-priv", secret))
    assert not secret.stat().st_mode & 0o077
    assert len(base64.b64decode(secret.read_bytes())) == 64
    now = dt.datetime.now(dt.timezone.utc).replace(microsecond=0)
    blob = patch.read_bytes()
    asset = dict(url="releases/1.0.1/test.bin", sha256=hashlib.sha256(blob).hexdigest(), size=len(blob))
    delta = dict(**asset, fromVersion="1.0.0", fromTreeSha256=hashes[0], format="zdelta-v1")
    platform = dict(installer=asset, archive=asset, treeSha256=hashes[1], deltas=[delta])
    feed = dict(schemaVersion=1, channel="stable", version="1.0.1", engineVersion="160",
                minBinaryVersion="1.0.0", publishedAt=now.isoformat(),
                expiresAt=(now + dt.timedelta(days=10)).isoformat(),
                rolloutPercent=0, platforms={"darwin-arm64": platform})
    src, first, second = d / "feed", d / "go.json", d / "pion.json"
    src.write_text(json.dumps(feed, separators=(",", ":")))
    flags = ["--in", src, "--key-id", "fixture", "--priv-key-file", secret]
    run(go, "build-manifest", *flags, "--out", first)
    opts = ["--key-id", "fixture", "--public-key", key["publicKey"]]
    # Go marshals its typed manifest in struct field order before signing.
    # Verify both JSON meaning and the exact bytes authenticated on the wire.
    go_env = json.loads(first.read_bytes())
    signed = base64.b64decode(go_env["signed"], validate=True)
    assert json.loads(signed) == feed
    assert run(pion, "verify-envelope", "--in", first, *opts) == signed + b"\n"
    src.write_bytes(signed)
    run(pion, "sign", *flags, "--out", second)
    assert run(oracle, key["publicKey"], second) == signed
    pion_env = json.loads(second.read_bytes())
    assert pion_env == go_env
    signature = base64.b64decode(go_env["sigs"][0]["sig"], validate=True)
    assert len(signature) == 64 and base64.b64decode(pion_env["sigs"][0]["sig"], validate=True) == signature
    # A non-canonical but valid payload must be signed over its actual bytes.
    src.write_text(json.dumps(feed, indent=2) + "\n")
    run(pion, "sign", *flags, "--out", second)
    assert run(oracle, key["publicKey"], second) == src.read_bytes()
    env = json.loads(second.read_bytes())
    env["signed"] = go_env["signed"]
    second.write_text(json.dumps(env))
    run(pion, "verify-envelope", "--in", second, *opts, reject=True)
    secret.unlink()
    print(generator.name, "keygen: both directions verified, raw payload + signature identical, tamper rejected")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("assertions must be enabled")
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        go, pion, oracle = d / "go-cli", d / "pion-cli", d / "oracle"
        module = d / "go"
        shutil.copytree(ROOT / "updater", module)
        shutil.copyfile(Path(__file__).with_name("oracle.go"), module / "oracle.go")
        run("go", "build", "-o", go, "./cmd/zan-release-tool", cwd=module)
        run("go", "build", "-o", oracle, "oracle.go", cwd=module)
        run(os.environ["PIONC"], "build", "-o", pion, "updater_pion")
        fixture(d / "old", d / "new")
        hashes, patches = check_delta(d, "darwin-arm64")
        win_hashes, _ = check_delta(d, "win32-x64")
        assert hashes[0] == win_hashes[0] and hashes[1] != win_hashes[1]
        check_feed(d, hashes, patches[0], go)
        check_feed(d, hashes, patches[1], pion)
