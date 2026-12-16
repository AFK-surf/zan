"""Offline checks for native CI, with synthetic modules and no downloaded icons."""
import io
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest import mock

from run_win_tests import linker_flags

SCRIPTS = Path(__file__).resolve().parent


class NativeCI(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    @mock.patch.object(sys, "platform", "win32")
    def test_linker(self):
        compiler = self.root / "clang++.exe"
        self.assertEqual(linker_flags(str(compiler)), [])
        (self.root / "lld-link.exe").touch()
        self.assertEqual(linker_flags(str(compiler)), ["-fuse-ld=lld"])
        self.assertEqual(linker_flags(str(self.root / "cl.exe")), [])
        self.assertEqual(linker_flags("clang++.exe"), [])

        spaced = self.root / "Program Files" / "LLVM"
        spaced.mkdir(parents=True)
        (spaced / "lld-link.exe").touch()
        self.assertEqual(linker_flags(str(spaced / "ClAnG++.EXE")), ["-fuse-ld=lld"])

    def test_bad_inventory_never_falls_back_to_test(self):
        path = self.root / "inventory.tsv"
        for data, message in [(None, "Expected runtime inventory"), ("  ", "Empty runtime inventory"),
                              ("ZAN_ENTRY\tunknown\n", "Missing runtime actions")]:
            if data is not None:
                path.write_text(data)
            result = subprocess.run(
                [sys.executable, "-B", str(SCRIPTS / "real_browser/build_trace.py"), "--inventory", str(path)],
                cwd=self.root, env=dict(os.environ, PIONC="must-not-run-pionc"), capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(message.encode(), result.stderr)

    def test_module_selection(self):
        scripts = self.root / "ui/scripts"
        scripts.mkdir(parents=True)
        generator = scripts / "gen_icon_pack.py"
        shutil.copyfile(SCRIPTS / generator.name, generator)
        mapping = scripts / "icon_map.txt"
        mapping.write_text("a Alpha outlined\nb Beta filled\nc Alpha outlined\n")
        subprocess.run([sys.executable, "-I", str(generator), "--module-lists", str(self.root)], check=True)
        for style, component in [("outlined", "Alpha"), ("filled", "Beta")]:
            self.assertEqual((self.root / (style + ".list")).read_bytes(),
                             f"package/{component}/index.mjs\n".encode())

    @unittest.skipIf(os.name == "nt", "POSIX shell integration runs in native-ui-offline")
    def test_pinned_archive_and_legacy_cache(self):
        scripts = self.root / "ui/scripts"
        scripts.mkdir(parents=True)
        shutil.copyfile(SCRIPTS / "gen_icon_pack.py", scripts / "gen_icon_pack.py")
        script = (SCRIPTS / "deps-icons.sh").read_text()
        version = re.search(r"(?m)^VER=(.+)$", script)[1]
        src = self.root / "ui/deps/icon_pack_src"
        cache = src / (version + "-tgz")
        cache.mkdir(parents=True)
        body = b'maskId:"x",createElement("path",{d:"M0 0 L1 1",stroke:"black"})'
        for style in ("outlined", "filled"):
            path = cache / (style + ".tgz")
            with tarfile.open(path, "w:gz") as archive:
                for name in ("Alpha", "Beta"):
                    info = tarfile.TarInfo(f"package/{name}/index.mjs")
                    info.size = len(body)
                    archive.addfile(info, io.BytesIO(body))
            script = re.sub(style.upper() + "_SHA256=[0-9a-f]+",
                            style.upper() + "_SHA256=" + hashlib.sha256(path.read_bytes()).hexdigest(), script)
        (scripts / "deps-icons.sh").write_text(script)
        mapping = scripts / "icon_map.txt"

        def generate(name):
            mapping.write_text(f"first {name} outlined\nsecond Beta filled\n")
            return subprocess.run(["bash", str(scripts / "deps-icons.sh")], capture_output=True,
                                  env=dict(os.environ, ZAN_ICONS="central"))

        for name in ("Alpha", "Beta"):
            result = generate(name)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertFalse((src / version).exists())
        self.assertNotEqual(generate("Missing").returncode, 0)
        (cache / "filled.tgz").write_bytes(b"bad")
        self.assertIn(b"has SHA-256", generate("Beta").stderr)
        for style in ("outlined", "filled"):
            package = src / version / style / "package"
            (package / "Beta").mkdir(parents=True)
            (package / "package.json").write_text("{}")
            (package / "Beta/index.mjs").write_bytes(body)
        result = generate("Beta")
        self.assertEqual(result.returncode, 0, result.stderr)
        for path in ("pion.toml", "src/pack.pion"):
            self.assertEqual((self.root / "ui/deps/icon_pack" / path).read_bytes(),
                             (self.root / "installer/deps/icon_pack" / path).read_bytes())


if __name__ == "__main__":
    unittest.main()
