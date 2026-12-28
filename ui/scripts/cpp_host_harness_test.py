#!/usr/bin/env python3
"""Self-tests for ui/scripts/cpp_host_harness.py."""

from __future__ import annotations

from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from contextlib import ExitStack
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from unittest import mock

import cpp_host_harness as harness


def test_extract_slice() -> None:
    src = "alpha\nSTART\nbody\nEND\nomega\n"
    assert harness.extract_slice(src, "START\n", "END\n") == "START\nbody\n"
    assert (
        harness.extract_slice(src, "START\n", "END\n", include_end=True)
        == "START\nbody\nEND\n"
    )
    try:
        harness.extract_slice(src, "MISSING", "END")
    except ValueError:
        pass
    else:
        raise AssertionError("expected ValueError for missing start marker")


def test_extract_braced() -> None:
    src = r'''
// leading comment
int Foo::Bar(int x) {
  const char* s = "ignore { and } and \"}\"";
  const char c = '}';
  // line comment with }
  /* block comment with {{{ and }}} */
  const char* raw = R"tag(raw { } )) )tag";
  if (x > 0) {
    return x + 1;
  }
  return (s && c && raw) ? 0 : 1;
}
int After() { return 42; }
'''
    got = harness.extract_braced(src, "int Foo::Bar(int x)")
    assert got.startswith("int Foo::Bar(int x) {")
    assert got.endswith("\n}")
    assert "After()" not in got
    assert 'R"tag(raw { } )) )tag"' in got

    try:
        harness.extract_braced("void Broken() { int x = 1;", "void Broken()")
    except ValueError:
        pass
    else:
        raise AssertionError("expected ValueError for unclosed brace")


def test_platform_helpers() -> None:
    with mock.patch.object(sys, "platform", "win32"):
        assert not harness.is_unix_sanitizer_host()
        assert harness.sanitizer_flags() == []
        assert harness.exe_name("probe") == "probe.exe"
        assert harness.exe_name("probe.exe") == "probe.exe"
    with mock.patch.object(sys, "platform", "darwin"):
        assert harness.is_unix_sanitizer_host()
        assert "-fsanitize=address,undefined" in harness.sanitizer_flags()
        assert harness.exe_name("probe") == "probe"
    with mock.patch.object(sys, "platform", "linux"):
        assert harness.is_unix_sanitizer_host()
        assert "-fno-omit-frame-pointer" in harness.sanitizer_flags()
        assert harness.exe_name("probe") == "probe"
    with tempfile.TemporaryDirectory() as td:
        real_work = Path(td) / "real_work"
        real_work.mkdir()
        target = real_work / "mocks" / "a.h"
        target.parent.mkdir()
        target.write_text("#pragma once\n", encoding="utf-8")
        if os.name != "nt":
            link_work = Path(td) / "link_work"
            os.symlink(real_work, link_work)
            b = harness._Build(["clang++", str(target)], str(link_work / "out"), link_work)
            assert b.norm_path(str(target)) == f"{harness.WORK_TOKEN}/mocks/a.h"
            assert b.shadow_probes([str(target)] * 2) == [f"{harness.WORK_TOKEN}/mocks/a.h"]


def test_linker_flags() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        compiler = str(Path(tmp) / "clang++")
        version = subprocess.CompletedProcess([], 0, "clang version 19", " (test)")
        with mock.patch.object(harness.subprocess, "run", return_value=version) as run:
            assert harness.is_clang(compiler)
            # Use a mock identity because the compiler itself is synthetic.
            with mock.patch.object(harness, "_file_identity", return_value={}):
                ident = harness._compiler_identity(compiler, os.environ.get("PATH", ""))
                assert ident == {"version": "clang version 19 (test)", "rc": 0}
            run.assert_called_once()
            with mock.patch.dict(os.environ, {"PATH": tmp}):
                assert harness.is_clang(compiler)
                assert run.call_count == 2
        linker = Path(tmp) / "ld.lld"
        with mock.patch.object(sys, "platform", "linux"), mock.patch.object(
            harness, "is_clang", return_value=True
        ) as clang, mock.patch.object(harness.shutil, "which", return_value=None) as which:
            assert harness.linker_flags(compiler + ".exe") == []
            clang.assert_not_called()
            assert harness.linker_flags(compiler) == []
            linker.mkdir()
            assert harness.linker_flags(compiler) == []
            linker.rmdir()
            linker.touch()
            with mock.patch.object(harness.os, "access", return_value=False):
                assert harness.linker_flags(compiler) == []
            linker.chmod(0o755)
            which.reset_mock()
            assert harness.cxx_command(compiler) == [compiler, "-fuse-ld=lld"]
            which.assert_not_called()
            which.return_value = str(linker)
            assert harness.linker_flags("clang++") == ["-fuse-ld=lld"]
            which.assert_called_once_with("ld.lld")
            clang.return_value = False
            assert harness.linker_flags("g++") == []

        with mock.patch.object(sys, "platform", "darwin"), mock.patch.object(harness, "is_clang") as clang:
            (Path(tmp) / "lld-link.exe").touch()
            assert harness.linker_flags(compiler) == []
            assert harness.linker_flags(compiler + ".exe") == []
            clang.assert_not_called()


def test_compile_and_run() -> None:
    code = r'''
#include <iostream>
#if defined(__linux__) && defined(__clang__)
#if !__has_feature(address_sanitizer) || !__has_feature(undefined_behavior_sanitizer)
#error "Linux Clang host tests must enable ASan and UBSan"
#endif
#endif
#include "mock_dep.h"

int main(int argc, char**) {
  std::cout << "HARNESS_SELFTEST=" << MOCK_VAL << ":" << TEST_DEF << ":" << argc << "\n";
  return 0;
}
'''
    out = harness.compile_and_run(
        code,
        "harness_selftest",
        defines=["TEST_DEF=7"],
        args=["ok"],
        unsafe_buffer_usage=True,
        mock_headers={"mock_dep.h": "#pragma once\nconstexpr int MOCK_VAL = 42;\n"},
        capture_output=True,
    )
    assert out.strip() == "HARNESS_SELFTEST=42:7:2", out


def test_parse_depfile() -> None:
    unix = "out/x: ui/scripts/a_test.cc \\\n  /usr/include/c++/14/vector engine/overlay/a\\ b.h \\\n  odd$$name.h has\\#hash.h\n"
    assert harness.parse_depfile(unix) == [
        "ui/scripts/a_test.cc", "/usr/include/c++/14/vector", "engine/overlay/a b.h", "odd$name.h", "has#hash.h"]
    # clang on Windows: a drive letter in the target and the prerequisites, spaces escaped, CRLF line ends.
    win = ("C:\\a\\ui\\out\\x.exe: ui\\scripts\\x_test.cc \\\r\n"
           "  C:\\Program\\ Files\\LLVM\\lib\\clang\\20\\include\\stddef.h \\\r\n"
           "  C:\\Program\\ Files\\Microsoft\\ Visual\\ Studio\\2022\\VC\\include\\vector \\\r\n"
           "  C:/Users/RUNNER~1/AppData/Local/Temp/zan_x/mocks\\base/values.h\r\n")
    assert harness.parse_depfile(win) == [
        "ui\\scripts\\x_test.cc",
        "C:\\Program Files\\LLVM\\lib\\clang\\20\\include\\stddef.h",
        "C:\\Program Files\\Microsoft Visual Studio\\2022\\VC\\include\\vector",
        "C:/Users/RUNNER~1/AppData/Local/Temp/zan_x/mocks\\base/values.h",
    ]
    assert harness.parse_depfile("x.exe:\n") == []
    try:
        harness.parse_depfile("C:\\no\\rule\\here.h")
    except ValueError:
        pass
    else:
        raise AssertionError("expected ValueError for a depfile with no rule")


def _quiet(cmd: list[str]) -> tuple[int, str]:
    proc = harness.run_capture(cmd, merge_stderr=False, prefix="zan_cas_quiet_")
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


class _Cas:
    """A scratch tree with its own CAS and outcome counts, and a compiler command builder."""

    def __init__(self, root: Path) -> None:
        self.root = root
        self.cas = root / "cas"
        self.stats = root / "stats"
        self.env = {harness.CAS_DIR_ENV: str(self.cas), harness.CAS_STATS_ENV: str(self.stats)}
        self.cxx = harness.cxx_command(harness.cxx_compiler())

    def write(self, rel: str, text: str) -> Path:
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text, encoding="utf-8")
        return p

    def cmd(self, *args: str, out: str = "bin/probe") -> tuple[list[str], str]:
        exe = str(self.root / harness.exe_name(out))
        Path(exe).parent.mkdir(parents=True, exist_ok=True)
        return [*self.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", *args, "-o", exe], exe

    def scope(self, extra_env: dict[str, str] | None = None) -> ExitStack:
        """This tree's CAS settings, with the tree standing in for the repository (its -I directories are ours),
        and none of the outer environment that steers header search (CI sets CPATH for Pion, say)."""
        stack = ExitStack()
        stack.enter_context(mock.patch.dict(os.environ, self.env))
        for k in ("CPATH", *harness._UNCACHED_ENV):
            os.environ.pop(k, None)  # put back by patch.dict on exit
        os.environ.update(extra_env or {})
        stack.enter_context(mock.patch.object(harness, "REPO_ROOT", self.root))
        return stack

    def build(self, *args: str, out: str = "bin/probe", work: Path | None = None, patch: bool = True,
              extra_env: dict[str, str] | None = None) -> tuple[str, int]:
        cmd, exe = self.cmd(*args, out=out)
        if patch:
            with self.scope(extra_env):
                rc, _, kind = harness.cas_build(cmd, exe, work=work, run=_quiet)
        else:  # the caller entered scope() (never patch process-wide state from several threads)
            rc, _, kind = harness.cas_build(cmd, exe, work=work, run=_quiet)
        if rc != 0:
            return kind, -1
        return kind, subprocess.run([exe]).returncode


def test_cas_build_core_and_shadow() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        t = _Cas(Path(tmp))
        inc = t.root / "inc"
        t.write("inc/val.h", "#pragma once\nconstexpr int kVal = 3;\n")
        src = str(t.write("main.cc", '#include "val.h"\nint main() { return kVal; }\n'))
        args = (f"-I{inc}", src)
        assert t.build(*args) == ("miss", 3)
        assert t.build(*args) == ("hit", 3)  # cold, then warm: the binary still runs
        t.write("inc/val.h", "#pragma once\nconstexpr int kVal = 4;\n")  # a header it read
        assert t.build(*args) == ("miss", 4)
        assert t.build(*args) == ("hit", 4)
        assert t.build("-DUNUSED=1", *args) == ("miss", 4)  # another macro (or flag) is another key
        assert t.build("-DUNUSED=1", *args) == ("hit", 4)

        # A header that would now be found first, in an earlier -I directory than the one it came from.
        early = t.root / "early"
        early.mkdir()
        shadow_args = (f"-I{early}", f"-I{inc}", src)
        assert t.build(*shadow_args) == ("miss", 4)
        assert t.build(*shadow_args) == ("hit", 4)
        (early / "val.h").write_text("#pragma once\nconstexpr int kVal = 5;\n", encoding="utf-8")
        assert t.build(*shadow_args) == ("miss", 5)

        # A header that another header includes by a quoted name and that a new file beside it would now replace.
        t.write("inc/sub/a.h", '#pragma once\n#include "v.h"\n')
        t.write("inc/v.h", "#pragma once\nconstexpr int kV = 8;\n")
        nested = str(t.write("nested.cc", "#include <sub/a.h>\nint main() { return kV; }\n"))
        assert t.build(f"-I{inc}", nested, out="bin/nested") == ("miss", 8)
        assert t.build(f"-I{inc}", nested, out="bin/nested") == ("hit", 8)
        t.write("inc/sub/v.h", "#pragma once\nconstexpr int kV = 9;\n")
        assert t.build(f"-I{inc}", nested, out="bin/nested") == ("miss", 9)

        counts = harness.cas_stats(t.stats)
        assert (counts["hit"], counts["miss"], counts["bypass"], counts["fail"]) == (5, 7, 0, 0), counts
        with mock.patch.dict(os.environ, t.env):
            assert harness.cas_summary(t.stats) == "cpp_cas hit=5 miss=7 bypass=0 fail=0"


def test_cas_build_corruption_and_recovery() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        t = _Cas(Path(tmp))
        inc = t.root / "inc"
        early = t.root / "early"
        t.write("inc/val.h", "#pragma once\nconstexpr int kVal = 4;\n")
        t.write("early/val.h", "#pragma once\nconstexpr int kVal = 5;\n")
        src = str(t.write("main.cc", '#include "val.h"\nint main() { return kVal; }\n'))
        shadow_args = (f"-I{early}", f"-I{inc}", src)
        assert t.build(*shadow_args) == ("miss", 5)

        # A broken manifest (bad JSON, or JSON of the wrong shape), a damaged binary, a dependency that is gone:
        # never a hit, and the build still works.
        build = harness._Build(t.cmd(*shadow_args)[0], t.cmd(*shadow_args)[1], None)
        with t.scope():
            shadow_key = build.key()
        latest = Path(harness._manifest_path(str(t.cas), shadow_key))
        good = json.loads(latest.read_text(encoding="utf-8"))
        for broken in ("{not json", "null", "[]", '{"schema": 1}'):
            latest.write_text(broken, encoding="utf-8")
            assert t.build(*shadow_args) == ("miss", 5), broken
            # Rewritten whole by that build. (Its binary may differ byte for byte: a PE carries a link time.)
            again = json.loads(latest.read_text(encoding="utf-8"))
            assert harness._valid_manifest(again, shadow_key), broken
            assert (again["deps"], again["probes"]) == (good["deps"], good["probes"]), broken
            blob_file = t.cas / "v1" / "b" / again["blob"][:2] / again["blob"]
            assert harness._sha256_file(blob_file) == again["blob"], broken
            assert t.build(*shadow_args) == ("hit", 5), broken
        blob_name = json.loads(latest.read_text(encoding="utf-8"))["blob"]
        blob = t.cas / "v1" / "b" / blob_name[:2] / blob_name
        blob.write_bytes(blob.read_bytes() + b"x")
        assert t.build(*shadow_args)[0] == "miss"
        manifest = json.loads(latest.read_text(encoding="utf-8"))
        manifest["deps"].append([str(t.root / "gone.h"), "0" * 64])
        latest.write_text(json.dumps(manifest), encoding="utf-8")
        assert t.build(*shadow_args) == ("miss", 5)
        assert t.build(*shadow_args) == ("hit", 5)

        # The linker is part of what a build is: another one is another key.
        with mock.patch.dict(os.environ, t.env):
            with mock.patch.object(harness, "_linker_identity", return_value={"realpath": "ld-a"}):
                key_a = build.key()
            with mock.patch.object(harness, "_linker_identity", return_value={"realpath": "ld-b"}):
                key_b = build.key()
        assert key_a != key_b


def test_cas_build_uncacheable_and_multi_src() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        t = _Cas(Path(tmp))
        inc = t.root / "inc"
        # A build that fails is never kept; one that asks __has_include is never cached.
        bad = t.write("bad.cc", "int main() { return undefined_name; }\n")
        assert t.build(str(bad)) == ("fail", -1)
        assert t.build(str(bad)) == ("fail", -1)
        probe = t.write("probe.cc", '#if __has_include("later.h")\n#error later\n#endif\nint main() { return 0; }\n')
        assert t.build(str(probe), out="bin/has") == ("bypass", 0)
        t.write("later.h", "")
        assert t.build(str(probe), out="bin/has") == ("fail", -1)
        t.write("inc/stamp.h", "#pragma once\ninline const char* Stamp() { return __TIME__; }\n")
        stamp = str(t.write("stamp.cc", '#include "stamp.h"\nint main() { return Stamp()[0] ? 0 : 1; }\n'))
        assert t.build(f"-I{inc}", stamp, out="bin/stamp") == ("bypass", 0)
        assert t.build(f"-I{inc}", stamp, out="bin/stamp") == ("bypass", 0)

        # Two sources in one command: a header only the first one reads still counts.
        t.write("inc/one.h", "#pragma once\nconstexpr int kOne = 1;\n")
        first = t.write("one.cc", '#include "one.h"\nint one() { return kOne; }\n')
        second = t.write("two.cc", "int one();\nint main() { return one() + 1; }\n")
        pair = (f"-I{inc}", str(first), str(second))
        assert t.build(*pair, out="bin/pair") == ("miss", 2)
        assert t.build(*pair, out="bin/pair") == ("hit", 2)
        t.write("inc/one.h", "#pragma once\nconstexpr int kOne = 6;\n")
        assert t.build(*pair, out="bin/pair") == ("miss", 7)

        counts = harness.cas_stats(t.stats)
        assert (counts["hit"], counts["miss"], counts["bypass"], counts["fail"]) == (1, 2, 3, 3), counts
        with mock.patch.dict(os.environ, t.env):
            assert harness.cas_summary(t.stats) == "cpp_cas hit=1 miss=2 bypass=3 fail=3"


def test_cas_build_bypass_and_cpath() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        t = _Cas(Path(tmp))
        inc = t.root / "inc"
        t.write("inc/val.h", "#pragma once\nconstexpr int kVal = 4;\n")
        src = str(t.write("main.cc", '#include "val.h"\nint main() { return kVal; }\n'))
        assert t.build(f"-I{inc}", src, out="bin/edge") == ("miss", 4)

        # Outside what the cache accounts for: linked libraries, objects, other header search flags, an -I directory
        # outside the repository and the run, environment that adds headers. Built as asked, never kept.
        outside = tempfile.mkdtemp()
        try:
            wl = {"win32": "-Wl,/STACK:1048576", "darwin": "-Wl,-dead_strip"}.get(sys.platform, "-Wl,--as-needed")
            for extra in (["-L" + str(t.root)], [wl], ["-isystem", str(inc)], [f"-I{outside}"]):
                assert t.build(*extra, f"-I{inc}", src, out="bin/edge") == ("bypass", 4), extra
            assert t.build(f"-I{inc}", src, out="bin/edge", extra_env={"CPATH": outside}) == ("bypass", 4)
        finally:
            os.rmdir(outside)
        assert t.build(f"-I{inc}", src, out="bin/edge") == ("hit", 4)

        # CPATH inside the repository (Windows CI points it at the Pion runtime there): cached, and searched for
        # headers that would shadow a used one like any -I directory.
        t.write("cpath/b/cp.h", "#pragma once\nconstexpr int kCp = 11;\n")
        (t.root / "cpath" / "a").mkdir()
        cp_src = str(t.write("cp.cc", "#include <cp.h>\nint main() { return kCp; }\n"))
        cpath = {"CPATH": os.pathsep.join([str(t.root / "cpath" / "a"), str(t.root / "cpath" / "b")])}
        assert t.build(cp_src, out="bin/cp", extra_env=cpath) == ("miss", 11)
        assert t.build(cp_src, out="bin/cp", extra_env=cpath) == ("hit", 11)
        t.write("cpath/a/cp.h", "#pragma once\nconstexpr int kCp = 12;\n")
        assert t.build(cp_src, out="bin/cp", extra_env=cpath) == ("miss", 12)

        # An empty CPATH entry (leading, or two separators in a row) is the working directory: a header that appears
        # there, ahead of the one used, is a miss too.
        for n, spell in enumerate((lambda a, b: os.pathsep + b, lambda a, b: a + os.pathsep * 2 + b)):
            here = t.root / f"cwd{n}"
            t.write(f"cwd{n}/b/cpe.h", "#pragma once\nconstexpr int kCpe = 21;\n")
            (here / "a").mkdir()
            empty_src = str(t.write(f"cwd{n}/sub/cp_empty.cc", "#include <cpe.h>\nint main() { return kCpe; }\n"))
            env = {"CPATH": spell(str(here / "a"), str(here / "b"))}
            old_cwd = os.getcwd()
            os.chdir(here)
            try:
                assert t.build(empty_src, out=f"bin/cpe{n}", extra_env=env) == ("miss", 21), n
                assert t.build(empty_src, out=f"bin/cpe{n}", extra_env=env) == ("hit", 21), n
                t.write(f"cwd{n}/cpe.h", "#pragma once\nconstexpr int kCpe = 22;\n")
                assert t.build(empty_src, out=f"bin/cpe{n}", extra_env=env) == ("miss", 22), n
            finally:
                os.chdir(old_cwd)


def test_cas_admission() -> None:
    """Every build outside what the cache accounts for runs exactly as asked and is never kept."""
    with tempfile.TemporaryDirectory() as tmp:
        t = _Cas(Path(tmp))
        outside = tempfile.mkdtemp()
        try:
            cases = [(["-L" + outside], {}), (["-lm"], {}), (["-Wl,-x"], {}), (["-Xlinker", "-x"], {}),
                     (["-framework", "Cocoa"], {}), (["lib.a"], {}), (["x.lib"], {}), (["x.o"], {}),
                     (["-isystem", tmp], {}), (["-idirafter", tmp], {}), (["-iquote", tmp], {}),
                     (["-include", "x.h"], {}), (["-imacros", "x.h"], {}), ([f"-I{outside}"], {}),
                     ([], {"CPATH": outside}), ([], {"CPATH": os.pathsep.join([tmp, outside])}),
                     ([], {"C_INCLUDE_PATH": tmp}), ([], {"CPLUS_INCLUDE_PATH": tmp}),
                     ([], {"OBJC_INCLUDE_PATH": tmp}), ([], {"OBJCPLUS_INCLUDE_PATH": tmp}),
                     ([], {"LDFLAGS": "-s"}),
                     ([], {"CLANG_CONFIG_FILE": "x.cfg"})]
            for extra, env in cases:
                cmd = ["clang++", "-std=c++20", *extra, str(Path(tmp) / "a.cc"), "-o", str(Path(tmp) / "a")]
                seen: list[list[str]] = []

                def run(c: list[str]) -> tuple[int, str]:
                    seen.append(c)
                    return 0, ""

                with t.scope(env):
                    assert harness.cas_build(cmd, str(Path(tmp) / "a"), run=run) == (0, "", "bypass"), (extra, env)
                assert seen == [cmd], (extra, env)  # as asked: no -MD, nothing stored
            assert not (t.cas / "v1").exists()
        finally:
            os.rmdir(outside)


def test_cas_scratch_file_names_itself() -> None:
    """With a scratch directory, a source that prints its own path is never reused from another run's."""
    with tempfile.TemporaryDirectory() as tmp:
        t = _Cas(Path(tmp))
        code = '#include <cstdio>\nint main() { std::printf("%s\\n", __FILE__); return 0; }\n'
        outs = []
        with t.scope():
            for name in ("one", "two"):
                work = Path(tmp) / name
                work.mkdir()
                outs.append(harness.compile_and_run(code, "names_itself", tmp_dir=work, sanitize=False,
                                                    include_overlay=False, capture_output=True).strip())
        assert outs[0].startswith(str(Path(tmp) / "one")) and outs[1].startswith(str(Path(tmp) / "two")), outs
        counts = harness.cas_stats(t.stats)
        assert (counts["hit"], counts["bypass"]) == (0, 2), counts


def test_cas_build_disabled_runs_command_as_is() -> None:
    seen: list[list[str]] = []

    def run(cmd: list[str]) -> tuple[int, str]:
        seen.append(cmd)
        return 0, "built"

    env = {k: v for k, v in os.environ.items() if k != harness.CAS_DIR_ENV}
    with mock.patch.dict(os.environ, env, clear=True):
        assert harness.cas_build(["cc", "a.cc", "-o", "a"], "a", run=run) == (0, "built", "bypass")
        assert harness.cas_summary("unused") == "cpp_cas off"
    assert seen == [["cc", "a.cc", "-o", "a"]]  # no -MD, nothing else added


def test_cas_mock_headers_and_scratch_dirs() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        t = _Cas(Path(tmp))
        code = '#include "mock_val.h"\nint main() { return MOCK_VAL; }\n'
        with t.scope():
            for value, rc in ((1, 1), (1, 1), (2, 2)):
                try:
                    harness.compile_and_run(code, "mock_probe", sanitize=False, include_overlay=False,
                                            mock_headers={"mock_val.h": f"#define MOCK_VAL {value}\n"})
                    got = 0
                except subprocess.CalledProcessError as exc:
                    got = exc.returncode
                assert got == rc, (value, got)
        # Each run had its own scratch directory, and the second still reused the first build; the third mock differed.
        counts = harness.cas_stats(t.stats)
        assert (counts["miss"], counts["hit"]) == (2, 1), counts


def test_cas_concurrent_writers_and_prune() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        t = _Cas(Path(tmp))
        a = str(t.write("a.cc", "int main() { return 0; }\n"))
        b = str(t.write("b.cc", "int main() { return 0; }\n"))
        # Four threads build the same thing at once (os.environ set once, outside them).
        with t.scope():
            with ThreadPoolExecutor(max_workers=4) as pool:
                results = list(pool.map(lambda i: t.build(a, out=f"bin/a{i}", patch=False), range(4)))
        assert all(rc == 0 for _, rc in results), results
        assert {kind for kind, _ in results} <= {"miss", "hit", "bypass"}, results
        assert not list(t.cas.rglob("*.tmp"))
        assert t.build(a, out="bin/a8") == ("hit", 0)
        assert t.build(b, out="bin/b") == ("miss", 0)

        # One more run that uses only a: pruning after it keeps a's entry and binary and drops b's entry.
        run = Path(tmp) / "run_stats"
        t.env[harness.CAS_STATS_ENV] = str(run)
        assert t.build(a, out="bin/a9") == ("hit", 0)
        (t.cas / "v1" / "m" / "zz.tmp").parent.mkdir(parents=True, exist_ok=True)
        (t.cas / "v1" / "m" / "zz.tmp").write_bytes(b"")
        removed_m, removed_b, kept = harness.cas_prune_unused(t.cas, run)
        assert (removed_m, kept > 0) == (2, True), (removed_m, removed_b, kept)  # b's manifest and the .tmp
        assert t.build(a, out="bin/a10") == ("hit", 0)
        assert t.build(b, out="bin/b2") == ("miss", 0)
        # No marks (nothing ran, or they could not be read): nothing is deleted.
        empty = Path(tmp) / "empty"
        empty.mkdir()
        assert harness.cas_prune_unused(t.cas, empty) == (0, 0, 0)
        assert harness.cas_prune_unused(t.cas, Path(tmp) / "missing") == (0, 0, 0)
        assert t.build(b, out="bin/b3") == ("hit", 0)
        # A run whose use of an entry could not be noted: nothing is deleted.
        broken = Path(tmp) / "broken_stats"
        broken.mkdir()
        (broken / "used_error").write_bytes(b"")
        name = next(n for n in os.listdir(run) if n.startswith("used."))
        (broken / name).write_bytes(b"")
        assert harness.cas_prune_unused(t.cas, broken) == (0, 0, 0)
        assert t.build(b, out="bin/b4") == ("hit", 0)
        # used_error is what a failed mark leaves.
        with mock.patch.dict(os.environ, {harness.CAS_STATS_ENV: str(Path(tmp) / "marks")}):
            real_open = open

            def failing_open(path, *a, **k):
                if os.path.basename(str(path)).startswith("used.") and "a" * 64 in str(path):
                    raise OSError("disk full")
                return real_open(path, *a, **k)

            with mock.patch("builtins.open", side_effect=failing_open):
                assert harness._cas_used("a" * 64, "b" * 64) is False
            assert harness._cas_used("c" * 64, "d" * 64) is True
        assert sorted(os.listdir(Path(tmp) / "marks")) == [f"used.{'c' * 64}.{'d' * 64}", "used_error"]
        # Neither mark could be written (a full disk): this process still deletes nothing.
        harness._USED_MARK_FAILED.clear()
        with mock.patch.dict(os.environ, {harness.CAS_STATS_ENV: str(Path(tmp) / "marks2")}):
            with mock.patch("builtins.open", side_effect=OSError("disk full")):
                assert harness._cas_used("e" * 64, "f" * 64) is False
        try:
            assert harness._USED_MARK_FAILED.is_set()
            assert harness.cas_prune_unused(t.cas, run) == (0, 0, 0)
        finally:
            harness._USED_MARK_FAILED.clear()
        assert harness.cas_prune_unused(t.cas, run)[2] > 0

def test_cas_syntax_check_and_explicit_lang() -> None:
    with tempfile.TemporaryDirectory(prefix="zan_cas_syntax_") as tmp:
        t = _Cas(Path(tmp))
        inc_dir = t.root / "inc"
        dep = t.write("inc/dep.h", "inline int dep_val() { return 1; }\n")
        hdr = t.write("inc/policy.h", '#include "dep.h"\ninline int ok() { return dep_val(); }\n')
        inc_src = t.write("src/probe.inc", '#include "dep.h"\nint main() { return dep_val() == 1 ? 0 : 1; }\n')

        with t.scope():
            # `-x c++` recognizes `.inc` and `.h` files as sources.
            assert t.build("-I", str(inc_dir), "-x", "c++", str(inc_src), patch=False) == ("miss", 0)
            assert t.build("-I", str(inc_dir), "-x", "c++", str(inc_src), patch=False) == ("hit", 0)

            # `cas_syntax_check` caches clean `-fsyntax-only` checks and invalidates on header edits.
            chk_cmd = [harness.cxx_compiler(), "-std=c++20", "-Wall", "-Wextra", "-Werror", "-x", "c++", "-fsyntax-only", "-I", str(inc_dir), str(hdr)]
            assert harness.cas_syntax_check(chk_cmd, run=_quiet)[::2] == (0, "miss")
            assert harness.cas_syntax_check(chk_cmd, run=_quiet)[::2] == (0, "hit")

            # Editing an included dependency must strictly miss (and catch a compile error without caching it).
            dep.write_text("inline int dep_val() { return 2; }\n", encoding="utf-8")
            assert harness.cas_syntax_check(chk_cmd, run=_quiet)[::2] == (0, "miss")
            assert harness.cas_syntax_check(chk_cmd, run=_quiet)[::2] == (0, "hit")

            hdr.write_text('#include "dep.h"\ninline int broken() { return undeclared_ident; }\n', encoding="utf-8")
            rc, out, kind = harness.cas_syntax_check(chk_cmd, run=_quiet)
            assert rc != 0 and kind == "fail" and "undeclared_ident" in out

            # Restoring the header returns to a valid cache hit for the prior clean content.
            hdr.write_text('#include "dep.h"\ninline int ok() { return dep_val(); }\n', encoding="utf-8")
            assert harness.cas_syntax_check(chk_cmd, run=_quiet)[::2] == (0, "hit")

            # `cas_check_call` raises CalledProcessError on compile failure.
            bad_cmd, bad_exe = t.cmd(str(t.write("src/bad.cc", "int main() { return nope; }\n")), out="bin/bad")
            try:
                harness.cas_check_call(bad_cmd, bad_exe)
                raise AssertionError("expected CalledProcessError")
            except subprocess.CalledProcessError as exc:
                assert exc.returncode != 0


def test_pch_strict_subset_and_cas_isolation() -> None:
    """Strict-subset PCH accelerates matching C++ TUs, keeps CAS hits valid after PCH deletion, and never hides missing includes."""
    import shutil

    with tempfile.TemporaryDirectory(prefix="zan_pch_test_") as tmp:
        t = _Cas(Path(tmp))
        pch_dir = t.root / "pch"
        inc_dir = t.root / "inc"
        t.write("inc/needs_uint.h", "#pragma once\ninline uint32_t need_u() { return 1; }\n")
        src = str(t.write("tiny.cc", "#include <cstdint>\nint main() { uint32_t x = 0; return (int)x; }\n"))
        missing_inc = str(t.write("missing_vec.cc", "#include <cstdint>\nint main() { std::vector<int> v{1}; return (int)v.size(); }\n"))
        non_self_contained = str(t.write("order.cc", '#include "needs_uint.h"\n#include <cstdint>\nint main() { return (int)need_u() - 1; }\n'))
        pch_env = {harness.PCH_DIR_ENV: str(pch_dir)}
        with mock.patch.object(harness, "_PCH_PROFILES", (("tiny", ("cstdint",)),)):
            assert t.build(src, out="bin/tiny", extra_env=pch_env) == ("miss", 0)
            if harness.is_clang(harness.cxx_compiler()):
                assert list(pch_dir.glob("*.pch")), "expected PCH artifact for matching <cstdint> TU"
            # Removing the temporary PCH directory must NOT invalidate the CAS entry (synthetic PCH header/pch are filtered from deps).
            shutil.rmtree(pch_dir, ignore_errors=True)
            assert t.build(src, out="bin/tiny", extra_env=pch_env) == ("hit", 0)
            # Missing <vector> include must still fail even with PCH enabled (strict-subset soundness).
            assert t.build(missing_inc, out="bin/missing", extra_env=pch_env) == ("fail", -1)
            # Local header included BEFORE <cstdint> must NOT have <cstdint> pre-injected by PCH (header self-containment).
            assert t.build(f"-I{inc_dir}", non_self_contained, out="bin/order", extra_env=pch_env) == ("fail", -1)


def test_run_built_exe_etxtbsy_retry() -> None:
    """_run_built_exe retries bounded ETXTBSY on Linux parallel probes, never retries non-ETXTBSY, and raises once exhausted."""
    import errno

    exe = Path("/tmp/fake_probe_exe")
    for capture in (False, True):
        # First 2 attempts raise ETXTBSY, 3rd succeeds -> passes with linear backoff.
        calls = 0
        sleeps: list[float] = []

        def flaky(*_a, **_kw):
            nonlocal calls
            calls += 1
            if calls <= 2:
                raise OSError(errno.ETXTBSY, "Text file busy")
            return subprocess.CompletedProcess([str(exe)], 0, stdout="ok\n", stderr="")

        target = "run_capture" if capture else "subprocess.run"
        with mock.patch.object(harness.time, "sleep", side_effect=sleeps.append):
            if capture:
                with mock.patch.object(harness, "run_capture", side_effect=flaky):
                    out = harness._run_built_exe(exe, ("--flag",), capture=True)
                assert out == "ok\n"
            else:
                with mock.patch.object(harness.subprocess, "run", side_effect=flaky):
                    out = harness._run_built_exe(exe, ("--flag",), capture=False)
                assert out == ""
        assert calls == 3, f"{target}: expected 3 attempts, got {calls}"
        assert sleeps == [0.02, 0.04], f"{target}: unexpected backoff {sleeps}"

        # Non-ETXTBSY (ENOENT) fails immediately without sleeping or retrying.
        calls = 0
        sleeps.clear()

        def enoent(*_a, **_kw):
            nonlocal calls
            calls += 1
            raise OSError(errno.ENOENT, "No such file or directory")

        with mock.patch.object(harness.time, "sleep", side_effect=sleeps.append):
            try:
                if capture:
                    with mock.patch.object(harness, "run_capture", side_effect=enoent):
                        harness._run_built_exe(exe, (), capture=True)
                else:
                    with mock.patch.object(harness.subprocess, "run", side_effect=enoent):
                        harness._run_built_exe(exe, (), capture=False)
                raise AssertionError(f"{target}: expected OSError(ENOENT)")
            except OSError as exc:
                assert exc.errno == errno.ENOENT
        assert calls == 1 and not sleeps, f"{target}: ENOENT must not retry (calls={calls}, sleeps={sleeps})"

        # Persistent ETXTBSY exhausts _ETXTBSY_MAX_ATTEMPTS and re-raises ETXTBSY.
        calls = 0
        sleeps.clear()

        def always_busy(*_a, **_kw):
            nonlocal calls
            calls += 1
            raise OSError(errno.ETXTBSY, "Text file busy")

        with mock.patch.object(harness.time, "sleep", side_effect=sleeps.append):
            try:
                if capture:
                    with mock.patch.object(harness, "run_capture", side_effect=always_busy):
                        harness._run_built_exe(exe, (), capture=True)
                else:
                    with mock.patch.object(harness.subprocess, "run", side_effect=always_busy):
                        harness._run_built_exe(exe, (), capture=False)
                raise AssertionError(f"{target}: expected OSError(ETXTBSY)")
            except OSError as exc:
                assert exc.errno == errno.ETXTBSY
        assert calls == harness._ETXTBSY_MAX_ATTEMPTS
        assert len(sleeps) == harness._ETXTBSY_MAX_ATTEMPTS - 1


def test_compile_and_run_win32_nominmax() -> None:
    """compile_and_run passes -DNOMINMAX on win32 by default (matching Chromium), honors nominmax=False, and avoids duplicates."""
    def _capture_cmd(platform: str, **kwargs: object) -> list[str]:
        seen: list[list[str]] = []

        def fake_build(cmd: list[str], _out: Path, **_kw: object) -> tuple[int, str, str]:
            seen.append(list(cmd))
            return 0, "", "bypass"

        with (
            mock.patch.object(sys, "platform", platform),
            mock.patch.object(harness, "linker_flags", return_value=[]),
            mock.patch.object(harness, "cas_build", side_effect=fake_build),
            mock.patch.object(harness, "_run_built_exe", return_value=""),
        ):
            harness.compile_and_run("int main() { return 0; }\n", "nominmax_cmd", sanitize=False, **kwargs)
        assert len(seen) == 1
        return seen[0]

    assert "-DNOMINMAX" in _capture_cmd("win32")
    assert "-DNOMINMAX" not in _capture_cmd("win32", nominmax=False)
    assert _capture_cmd("win32", defines=("NOMINMAX",)).count("-DNOMINMAX") == 1
    assert _capture_cmd("win32", defines=("NOMINMAX=1",)).count("-DNOMINMAX") == 0
    assert _capture_cmd("win32", extra_flags=("-DNOMINMAX",)).count("-DNOMINMAX") == 1
    assert _capture_cmd("win32", extra_flags=("-D", "NOMINMAX")).count("-DNOMINMAX") == 0
    assert "-DNOMINMAX" not in _capture_cmd("darwin")
    assert "-DNOMINMAX" not in _capture_cmd("linux")

    if sys.platform == "win32":
        code = r'''
#include <windows.h>
#include <iostream>
#include <limits>

int main() {
  std::cout << "WIN_NOMINMAX_OK=" << (std::numeric_limits<int>::max() > 0 ? 1 : 0) << "\n";
  return 0;
}
'''
        out = harness.compile_and_run(
            code,
            "win_nominmax_real",
            include_overlay=False,
            capture_output=True,
        )
        assert out.strip() == "WIN_NOMINMAX_OK=1", out

        opt_out_code = r'''
#ifdef NOMINMAX
#error "NOMINMAX must not be defined when nominmax=False"
#endif
int main() { return 0; }
'''
        harness.compile_and_run(
            opt_out_code,
            "win_nominmax_opt_out",
            include_overlay=False,
            nominmax=False,
        )


_PARALLEL_COMPILE_SUITES = (
    test_compile_and_run,
    test_compile_and_run_win32_nominmax,
    test_cas_build_core_and_shadow,
    test_cas_build_corruption_and_recovery,
    test_cas_build_uncacheable_and_multi_src,
    test_cas_build_bypass_and_cpath,
    test_cas_admission,
    test_cas_scratch_file_names_itself,
    test_cas_mock_headers_and_scratch_dirs,
    test_cas_concurrent_writers_and_prune,
    test_cas_syntax_check_and_explicit_lang,
    test_pch_strict_subset_and_cas_isolation,
)


def _run_suite(fn) -> None:
    fn()


def main() -> int:
    # Isolate this self-test's internal scratch compiles from the parent runner's CAS stats.
    os.environ.pop(harness.CAS_STATS_ENV, None)
    # Fast pure-Python suites run in-process; independent clang++-invoking CAS suites
    # run in isolated worker processes so os.environ patches stay strictly per-suite.
    workers = max(1, min(os.cpu_count() or 2, 4, len(_PARALLEL_COMPILE_SUITES)))
    with ProcessPoolExecutor(max_workers=workers) as pool:
        futures = [pool.submit(_run_suite, fn) for fn in _PARALLEL_COMPILE_SUITES]
        test_extract_slice()
        test_extract_braced()
        test_platform_helpers()
        test_linker_flags()
        test_parse_depfile()
        test_cas_build_disabled_runs_command_as_is()
        test_run_built_exe_etxtbsy_retry()
        for fut in futures:
            fut.result()
    print("CPP_HOST_HARNESS_TEST_OK (19 suites passed)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
