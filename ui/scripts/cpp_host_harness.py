#!/usr/bin/env python3
"""Shared stdlib-only harness for C++20 host-extraction tests under ui/scripts/."""

from __future__ import annotations

from collections.abc import Callable, Mapping, Sequence
from functools import lru_cache
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time

REPO_ROOT = Path(__file__).resolve().parents[2]
OVERLAY_DIR = REPO_ROOT / "engine/overlay"
ZAN_DIR = OVERLAY_DIR / "chrome/browser/ui/zan"


def cxx_compiler(default: str = "clang++") -> str:
    return os.environ.get("CXX") or default


@lru_cache(maxsize=4)
def is_clang(compiler: str) -> bool:
    try:
        proc = subprocess.run([compiler, "--version"], capture_output=True, text=True)
    except OSError:
        return False
    return "clang" in proc.stdout.lower()


def linker_flags(compiler: str) -> list[str]:
    """Prefer LLVM's linker only when the driver and linker are available."""
    directory, name = os.path.split(compiler)
    if sys.platform == "win32":
        if not directory and name.lower() in ("clang++", "clang++.exe"):
            directory, name = os.path.split(shutil.which(compiler) or compiler)
        if directory and name.lower() == "clang++.exe" and os.path.isfile(os.path.join(directory, "lld-link.exe")):
            return ["-fuse-ld=lld"]
        return []
    if not sys.platform.startswith("linux") or name.lower().endswith(".exe") or not is_clang(compiler):
        return []
    if directory:
        sibling = os.path.join(directory, "ld.lld")
        if os.path.isfile(sibling) and os.access(sibling, os.X_OK):
            return ["-fuse-ld=lld"]
    linker = shutil.which("ld.lld")
    if linker and os.path.isfile(linker) and os.access(linker, os.X_OK):
        return ["-fuse-ld=lld"]
    return []


def cxx_command(compiler: str) -> list[str]:
    return [compiler, *linker_flags(compiler)]


def is_unix_sanitizer_host() -> bool:
    return sys.platform in ("darwin", "linux")


def sanitizer_flags() -> list[str]:
    if is_unix_sanitizer_host():
        return ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    return []


def exe_name(name: str) -> str:
    if sys.platform == "win32" and not name.endswith(".exe"):
        return f"{name}.exe"
    return name


def extract_slice(
    source: str, start: str, end: str, *, include_end: bool = False
) -> str:
    idx = source.index(start)
    end_idx = source.index(end, idx)
    if include_end:
        end_idx += len(end)
    return source[idx:end_idx]


def upto(source: str, start: str, end: str, keep_start: bool = True) -> str:
    """The text from `start` (kept or not) to just before `end`: C++ of a patch's post-image, `start` unique in it."""
    assert source.count(start) == 1, f"{start!r} must occur once"
    tail = source.split(start, 1)[1].split(end, 1)[0]
    return start + tail if keep_start else tail


def _skip_cpp_non_code(source: str, i: int) -> int:
    """Advance past C++ comments or string/char literals starting at index i."""
    n = len(source)
    ch = source[i]
    nxt = source[i + 1] if i + 1 < n else ""
    if ch == "/" and nxt == "/":
        nl = source.find("\n", i + 2)
        return n if nl == -1 else nl + 1
    if ch == "/" and nxt == "*":
        end = source.find("*/", i + 2)
        return n if end == -1 else end + 2
    if ch == "R" and nxt == '"':
        paren = source.find("(", i + 2)
        if paren != -1:
            delim = source[i + 2 : paren]
            close = f"){delim}\""
            end = source.find(close, paren + 1)
            return n if end == -1 else end + len(close)
    if ch in ('"', "'"):
        j = i + 1
        while j < n:
            if source[j] == "\\":
                j += 2
                continue
            if source[j] == ch:
                return j + 1
            j += 1
        return n
    return i


def extract_braced(source: str, signature: str) -> str:
    """Extract a C++ function/block from `signature` through its matching `}`."""
    pos = source.index(signature)
    n = len(source)
    i = pos + len(signature)
    while i < n:
        skipped = _skip_cpp_non_code(source, i)
        if skipped != i:
            i = skipped
            continue
        if source[i] == "{":
            break
        i += 1
    if i >= n or source[i] != "{":
        raise ValueError(f"Opening brace not found for signature: {signature!r}")
    depth = 1
    i += 1
    while i < n and depth > 0:
        skipped = _skip_cpp_non_code(source, i)
        if skipped != i:
            i = skipped
            continue
        ch = source[i]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        i += 1
    if depth != 0:
        raise ValueError(f"Unclosed brace for signature: {signature!r}")
    return source[pos:i]


# Compiled-binary cache (CAS) for the host tests: with ZAN_CPP_CAS_DIR set, a build whose every input is unchanged
# copies its earlier binary instead of compiling it again. Only building is cached: every binary still runs. Any
# doubt (an input changed, gone or unreadable, a broken entry, a header that could now shadow one used) compiles.
CAS_SCHEMA = "zan-cpp-cas-1"
CAS_DIR_ENV = "ZAN_CPP_CAS_DIR"
CAS_STATS_ENV = "ZAN_CPP_CAS_STATS"
CAS_PRUNE_ENV = "ZAN_CPP_CAS_PRUNE_UNUSED"
CAS_KINDS = ("hit", "miss", "bypass", "fail")
# What else decides what the compiler and linker see.
CAS_ENV_VARS = (
    "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "INCLUDE", "LIB", "LIBPATH", "SDKROOT",
    "MACOSX_DEPLOYMENT_TARGET", "CFLAGS", "CXXFLAGS", "LDFLAGS", "CLANG_CONFIG_FILE", "WIN_TC_ID",
)
_SOURCE_EXTS = (".c", ".cc", ".cpp", ".cxx", ".m", ".mm")
_INCLUDE_FLAGS = ("-I", "-iquote", "-isystem", "-idirafter")
WORK_TOKEN = "<WORK>"


def _sha256_file(path: str | Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def _file_identity(path: str | None) -> dict[str, object] | None:
    if not path:
        return None
    real = os.path.realpath(path)
    st = os.stat(real)
    return {"path": path, "realpath": real, "size": st.st_size, "mtime_ns": st.st_mtime_ns}


@lru_cache(maxsize=8)
def _compiler_identity(compiler: str, path_env: str) -> dict[str, object]:
    ident = _file_identity(shutil.which(compiler) or compiler) or {}
    proc = subprocess.run([compiler, "--version"], capture_output=True, text=True, errors="replace")
    return {**ident, "version": proc.stdout + proc.stderr, "rc": proc.returncode}


@lru_cache(maxsize=8)
def _linker_identity(compiler: str, fuse_ld: str | None, path_env: str) -> dict[str, object] | None:
    """The linker the driver picks: `-fuse-ld=<name|path>` (lld is lld-link on Windows, ld.lld elsewhere) or the
    platform default, found beside the compiler first, then on PATH."""
    if fuse_ld and (os.path.isabs(fuse_ld) or os.sep in fuse_ld):
        names = [fuse_ld]
    elif fuse_ld == "lld":
        names = ["lld-link.exe", "lld-link"] if sys.platform == "win32" else ["ld.lld"]
    elif fuse_ld:
        names = [f"ld.{fuse_ld}", fuse_ld]
    else:
        names = ["link.exe", "lld-link.exe"] if sys.platform == "win32" else ["ld"]
    here = os.path.dirname(shutil.which(compiler) or compiler)
    for name in names:
        for cand in ([os.path.join(here, name)] if here and not os.path.isabs(name) else []) + [shutil.which(name) or name]:
            if cand and os.path.isfile(cand):
                return _file_identity(cand)
    return {"missing": names}


def parse_depfile(text: str) -> list[str]:
    """The prerequisites of the one rule a `-MD -MF` depfile holds: `\\ ` is a space, `\\#` a `#`, `$$` a `$`,
    backslash-newline a separator, and any other backslash part of a (Windows) path. The rule's target ends at the
    first `:` followed by whitespace, so `C:\\` drive letters in the target or the prerequisites stay whole."""
    text = text.replace("\r\n", "\n")
    sep = -1
    for i, ch in enumerate(text):
        if ch == ":" and (i + 1 == len(text) or text[i + 1] in " \t\n"):
            sep = i
            break
    if sep < 0:
        raise ValueError("depfile has no rule")
    deps: list[str] = []
    cur: list[str] = []
    i, rest = 0, text[sep + 1:]
    n = len(rest)
    while i < n:
        ch = rest[i]
        nxt = rest[i + 1] if i + 1 < n else ""
        if ch == "\\" and nxt == "\n":
            i += 2
            if cur:
                deps.append("".join(cur))
                cur = []
            continue
        if ch == "\\" and nxt in (" ", "#"):
            cur.append(nxt)
            i += 2
            continue
        if ch == "$" and nxt == "$":
            cur.append("$")
            i += 2
            continue
        if ch in " \t\n":
            if cur:
                deps.append("".join(cur))
                cur = []
            i += 1
            continue
        cur.append(ch)
        i += 1
    if cur:
        deps.append("".join(cur))
    return deps


def _split_parts(path: str) -> list[str]:
    return [p for p in path.replace("\\", "/").split("/") if p]


# Asked of a file the build reads, any of these makes its output depend on more than the files' contents.
_UNCACHEABLE = (b"__has_include", b"__DATE__", b"__TIME__", b"__TIMESTAMP__", b"#embed")
_HEX = frozenset("0123456789abcdef")


# What the cache does not take on: anything linked in from outside the build's own sources, header search beyond
# plain -I directories of this repository or run, and environment that adds headers, libraries or flags unseen.
_LINK_FLAGS = ("-L", "-l", "-Wl,", "-Xlinker", "-framework")
_LINK_INPUTS = (".a", ".lib", ".so", ".dylib", ".dll", ".o", ".obj")
_SEARCH_FLAGS = ("-isystem", "-idirafter", "-iquote", "-include", "-imacros")
_UNCACHED_ENV = ("C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "LDFLAGS", "CLANG_CONFIG_FILE")
# With a scratch directory, a file naming itself would bake that run's path into the binary another run reuses.
_NAMES_ITSELF = (b"__FILE__", b"__BASE_FILE__", b"source_location")
_USED_MARK_FAILED = threading.Event()  # a use this process could not note: its prune must delete nothing


def _is_digest(value: object) -> bool:
    return isinstance(value, str) and len(value) == 64 and set(value) <= _HEX


class _Build:
    """One compiler invocation `cmd` that writes `out`, with `work` the per-run scratch directory (if any)."""

    def __init__(self, cmd: Sequence[str], out: str | Path, work: str | Path | None) -> None:
        self.cmd = [str(c) for c in cmd]
        self.out = str(out)
        self.work = str(work) if work is not None else None

    def norm(self, value: str) -> str:
        """An argument with the output path and the scratch directory spelled the same in every run."""
        if self.out and value == self.out:
            return "<OUT>"
        if self.work:
            value = value.replace(self.work, WORK_TOKEN)
        return value

    def norm_path(self, path: str) -> str:
        """A file's name with a scratch-directory prefix (however the compiler spells it) as <WORK>/..."""
        if self.work:
            a = os.path.normcase(os.path.abspath(path))
            w = os.path.normcase(os.path.abspath(self.work))
            if a == w or a.startswith(w + os.sep):
                return WORK_TOKEN + a[len(w):].replace(os.sep, "/")
        return path

    def denorm(self, name: str) -> str:
        if self.work and name.startswith(WORK_TOKEN):
            return os.path.join(self.work, *_split_parts(name[len(WORK_TOKEN):]))
        return name

    def in_work(self, path: str) -> bool:
        return self.norm_path(path).startswith(WORK_TOKEN)

    def sources(self) -> list[str]:
        out: list[str] = []
        skip = False
        expect_lang = False
        explicit_lang = False
        for arg in self.cmd[1:]:
            if expect_lang:
                explicit_lang = arg != "none"
                expect_lang = False
                continue
            if skip:
                skip = False
                continue
            if arg == "-x":
                expect_lang = True
                continue
            if arg.startswith("-x") and len(arg) > 2:
                explicit_lang = arg[2:] != "none"
                continue
            if arg in ("-o", "-MF", "-include", *_INCLUDE_FLAGS):
                skip = True
                continue
            if not arg.startswith("-") and arg != self.out and (explicit_lang or arg.lower().endswith(_SOURCE_EXTS)):
                out.append(arg)
        return out

    def include_dirs(self, flags: Sequence[str] = _INCLUDE_FLAGS) -> list[str]:
        dirs: list[str] = []
        args = self.cmd[1:]
        for i, arg in enumerate(args):
            for flag in _INCLUDE_FLAGS:
                if arg == flag and i + 1 < len(args):
                    if flag in flags:
                        dirs.append(args[i + 1])
                elif arg.startswith(flag) and len(arg) > len(flag) and not arg.startswith(flag + "-"):
                    rest = arg[len(flag):]
                    if flag == "-I" and rest.startswith(("quote", "system", "dirafter")):
                        continue
                    if flag in flags:
                        dirs.append(rest)
        return dirs

    def roots(self) -> list[str]:
        return [os.path.normcase(os.path.abspath(r)) for r in (str(REPO_ROOT), os.getcwd(), self.work) if r]

    def within(self, d: str) -> bool:
        a = os.path.normcase(os.path.abspath(d))
        return any(a == r or a.startswith(r + os.sep) for r in self.roots())

    @staticmethod
    def cpath_dirs() -> list[str]:
        """CPATH's directories; in a non-empty CPATH an empty entry is the working directory, as for the compiler."""
        raw = os.environ.get("CPATH", "")
        return [d or "." for d in raw.split(os.pathsep)] if raw else []

    def eligible(self) -> bool:
        """Whether this build may go through the cache at all: only sources and headers it can account for (CPATH
        only when every directory in it is the repository's, the working directory's or the run's)."""
        if any(os.environ.get(k) for k in _UNCACHED_ENV):
            return False
        if not all(self.within(d) for d in self.cpath_dirs()):
            return False
        for arg in self.cmd[1:]:
            if arg.startswith(_LINK_FLAGS) or arg.startswith(_SEARCH_FLAGS):
                return False
            if not arg.startswith("-") and arg != self.out and arg.lower().endswith(_LINK_INPUTS):
                return False
        return all(self.within(d) for d in self.include_dirs(("-I",)))

    def search_dirs(self, deps: Sequence[str]) -> list[str]:
        """Where an `#include` could find a header: each source's and each file it read's own directory (quoted
        includes) and every -I/-iquote/-isystem/-idirafter directory."""
        seen: dict[str, str] = {}
        for d in [os.path.dirname(f) or "." for f in [*self.sources(), *deps]] + self.include_dirs() + self.cpath_dirs():
            seen.setdefault(os.path.normcase(os.path.abspath(d)), d)
        return list(seen.values())

    def user_roots(self) -> list[str]:
        """Directories whose files are this repository's or this run's (not the compiler's or the system's)."""
        roots = [os.getcwd(), str(REPO_ROOT), *([self.work] if self.work else []),
                 *(os.path.dirname(src) or "." for src in self.sources()), *self.include_dirs(("-I", "-iquote")),
                 *self.cpath_dirs()]
        return [os.path.normcase(os.path.abspath(r)) for r in roots]

    def key(self) -> str:
        """Everything but the headers found while compiling: the compiler and linker, the exact arguments (the
        scratch directory and the output path aside), the environment that steers them, the sources, and every
        file in a search directory inside the scratch directory (mock headers)."""
        files: list[tuple[str, str]] = []
        for arg in self.cmd[1:]:
            if arg != self.out and not arg.startswith("-") and os.path.isfile(arg):
                files.append((self.norm_path(arg), _sha256_file(arg)))
        work_dirs: list[tuple[str, list[tuple[str, str]]]] = []
        for d in self.include_dirs():
            if self.in_work(d):
                entries = []
                for root, subdirs, names in os.walk(d):
                    subdirs.sort()
                    for name in sorted(names):
                        p = os.path.join(root, name)
                        entries.append((os.path.relpath(p, d).replace("\\", "/"), _sha256_file(p)))
                work_dirs.append((self.norm_path(d), entries))
        fuse_ld = next((a.split("=", 1)[1] for a in reversed(self.cmd) if a.startswith("-fuse-ld=")), None)
        blob = {
            "schema": CAS_SCHEMA,
            "platform": sys.platform,
            "compiler": _compiler_identity(self.cmd[0], os.environ.get("PATH", "")),
            "linker": _linker_identity(self.cmd[0], fuse_ld, os.environ.get("PATH", "")),
            "cwd": os.getcwd(),
            "argv": [self.norm(a) for a in self.cmd[1:]],
            "env": {k: os.environ.get(k) for k in CAS_ENV_VARS},
            "files": files,
            "work_dirs": work_dirs,
        }
        return hashlib.sha256(json.dumps(blob, sort_keys=True).encode()).hexdigest()

    def shadow_probes(self, deps: Sequence[str]) -> list[str]:
        """Every place in a search directory where a file spelled as a tail of a dependency's path exists: a new
        file at one of them could be found instead of the one used, so the set must be the same to reuse a build."""
        by_top: dict[str, list[str]] = {}
        for d in self.search_dirs(deps):
            try:
                names = os.listdir(d)
            except OSError:
                continue
            for name in names:
                by_top.setdefault(os.path.normcase(name), []).append(d)
        found: set[str] = set()
        for dep in deps:
            parts = _split_parts(dep)
            # A relative name can be found whole; an absolute one from below its root or drive.
            longest = len(parts) - 1 if os.path.isabs(dep) or (parts and parts[0].endswith(":")) else len(parts)
            for k in range(1, longest + 1):
                tail = parts[-k:]
                for d in by_top.get(os.path.normcase(tail[0]), ()):
                    cand = os.path.join(d, *tail)
                    if os.path.exists(cand):
                        # One spelling per file, whichever directory name (`a/../b`) found it.
                        found.add(os.path.normcase(self.norm_path(os.path.abspath(cand))))
        return sorted(found)


def _stats_dir() -> str | None:
    stats = os.environ.get(CAS_STATS_ENV)
    if stats:
        try:
            os.makedirs(stats, exist_ok=True)
            return stats
        except OSError:
            return None
    return None


def _cas_record(kind: str) -> None:
    stats = _stats_dir()
    if stats:
        try:
            open(os.path.join(stats, f"{kind}.{os.getpid()}.{threading.get_ident()}.{time.monotonic_ns()}"), "wb").close()
        except OSError:
            pass


def _cas_used(key: str, blob: str) -> bool:
    """Note that this run used entry `key` and binary `blob` (what cas_prune_unused keeps). When that cannot be
    noted, a `used_error` mark stops the prune from deleting what this run may have used."""
    stats = _stats_dir()
    if not stats:
        return False
    try:
        open(os.path.join(stats, f"used.{key}.{blob}"), "wb").close()
        return True
    except OSError:
        _USED_MARK_FAILED.set()
        try:
            open(os.path.join(stats, "used_error"), "wb").close()
        except OSError:
            pass
        return False


def cas_stats(stats_dir: str | Path) -> dict[str, int]:
    counts = dict.fromkeys(CAS_KINDS, 0)
    try:
        for name in os.listdir(stats_dir):
            kind = name.split(".", 1)[0]
            if kind in counts:
                counts[kind] += 1
    except OSError:
        pass
    return counts


def cas_summary(stats_dir: str | Path | None) -> str:
    if not os.environ.get(CAS_DIR_ENV) or not stats_dir:
        return "cpp_cas off"
    c = cas_stats(stats_dir)
    return " ".join(["cpp_cas", *(f"{k}={c[k]}" for k in CAS_KINDS)])


def _atomic_write(path: str, data: bytes | None = None, src: str | None = None) -> None:
    """Write beside `path` under a name no other process or thread uses, then rename over it."""
    tmp = f"{path}.{os.getpid()}.{threading.get_ident()}.tmp"
    try:
        if src is not None:
            shutil.copy2(src, tmp)
        else:
            with open(tmp, "wb") as f:
                f.write(data or b"")
        os.replace(tmp, path)
    finally:
        try:
            os.remove(tmp)
        except OSError:
            pass


def _manifest_path(cas: str, key: str) -> str:
    return os.path.join(cas, "v1", "m", key[:2], key + ".json")


def _blob_path(cas: str, digest: str) -> str:
    return os.path.join(cas, "v1", "b", digest[:2], digest)


def _valid_manifest(manifest: object, key: str) -> bool:
    if not isinstance(manifest, dict) or manifest.get("schema") != CAS_SCHEMA or manifest.get("key") != key:
        return False
    deps, probes = manifest.get("deps"), manifest.get("probes")
    return (
        _is_digest(manifest.get("blob"))
        and isinstance(deps, list) and bool(deps)
        and all(isinstance(d, list) and len(d) == 2 and isinstance(d[0], str) and _is_digest(d[1]) for d in deps)
        and isinstance(probes, list) and all(isinstance(p, str) for p in probes)
    )


def _lookup(cas: str, build: _Build, key: str) -> bool:
    """Copy the cached binary to `build.out` when the entry for `key` still holds; False on any doubt."""
    mpath = _manifest_path(cas, key)
    if not os.path.isfile(mpath):
        return False
    with open(mpath, encoding="utf-8") as f:
        manifest = json.load(f)
    if not _valid_manifest(manifest, key):
        return False
    real_deps = []
    for name, digest in manifest["deps"]:
        path = build.denorm(name)
        if _sha256_file(path) != digest:
            return False
        real_deps.append(path)
    if build.shadow_probes(real_deps) != manifest["probes"]:
        return False
    blob = _blob_path(cas, manifest["blob"])
    if _sha256_file(blob) != manifest["blob"]:
        return False
    out_dir = os.path.dirname(build.out)
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)
    # Never run a binary in the cache itself: a running .exe is locked on Windows. Run a copy.
    shutil.copy2(blob, build.out)
    if os.name != "nt":
        os.chmod(build.out, os.stat(build.out).st_mode | 0o111)
    if _sha256_file(build.out) != manifest["blob"]:
        return False
    _cas_used(key, manifest["blob"])
    return True


def _scan_deps(build: _Build, depfile: str, run: Callable[[list[str]], tuple[int, str]]) -> list[str] | None:
    """Every file the build read: its depfile when it has one source; when it has several (a depfile then holds
    the last translation unit only), a `-M` pass over each of them. None unless every source is among them."""
    sources = build.sources()
    if not sources:
        return None
    if len(sources) == 1:
        with open(depfile, encoding="utf-8", errors="surrogateescape") as f:
            deps = parse_depfile(f.read())
    else:
        base: list[str] = []
        skip = False
        for arg in build.cmd:
            if skip:
                skip = False
                continue
            if arg == "-o":
                skip = True
                continue
            if arg not in sources:
                base.append(arg)
        deps = []
        for src in sources:
            fd, dep = tempfile.mkstemp(suffix=".d")
            os.close(fd)
            try:
                rc, _ = run([*base, "-Wno-unused-command-line-argument", "-M", "-MF", dep, src])
                if rc != 0:
                    return None
                with open(dep, encoding="utf-8", errors="surrogateescape") as f:
                    deps.extend(parse_depfile(f.read()))
            finally:
                os.remove(dep)
    seen = {os.path.normcase(os.path.abspath(d)) for d in deps}
    if any(os.path.normcase(os.path.abspath(s)) not in seen for s in sources):
        return None
    return deps


def _store(cas: str, build: _Build, key: str, deps: Sequence[str]) -> bool:
    roots = build.user_roots()
    tokens = _UNCACHEABLE + (_NAMES_ITSELF if build.work is not None else ())
    entries: dict[str, str] = {}
    for dep in deps:
        name = build.norm_path(dep)
        if name in entries:
            continue
        with open(dep, "rb") as f:
            data = f.read()
        entries[name] = hashlib.sha256(data).hexdigest()
        a = os.path.normcase(os.path.abspath(dep))
        if any(a.startswith(r + os.sep) for r in roots) and any(t in data for t in tokens):
            return False  # it asks whether a file exists, the time or its own path: same inputs, another binary
    digest = _sha256_file(build.out)
    blob = _blob_path(cas, digest)
    os.makedirs(os.path.dirname(blob), exist_ok=True)
    if not (os.path.isfile(blob) and _sha256_file(blob) == digest):
        _atomic_write(blob, src=build.out)
    manifest = {
        "schema": CAS_SCHEMA,
        "key": key,
        "deps": sorted([k, v] for k, v in entries.items()),
        "probes": build.shadow_probes(list(deps)),
        "blob": digest,
    }
    mpath = _manifest_path(cas, key)
    os.makedirs(os.path.dirname(mpath), exist_ok=True)
    _atomic_write(mpath, json.dumps(manifest, sort_keys=True).encode())
    _cas_used(key, digest)
    return True


def _default_run(cmd: list[str]) -> tuple[int, str]:
    return subprocess.run(cmd).returncode, ""


_CAS_ERRORS = (OSError, ValueError, KeyError, TypeError, AttributeError, subprocess.SubprocessError)
_EMPTY_SHA256 = hashlib.sha256(b"").hexdigest()


def _lookup_check(cas: str, build: _Build, key: str) -> bool:
    """Return True when a prior zero-output syntax check for `key` still holds; False on any doubt."""
    mpath = _manifest_path(cas, key)
    if not os.path.isfile(mpath):
        return False
    with open(mpath, encoding="utf-8") as f:
        manifest = json.load(f)
    if not _valid_manifest(manifest, key) or manifest["blob"] != _EMPTY_SHA256:
        return False
    real_deps = []
    for name, digest in manifest["deps"]:
        path = build.denorm(name)
        if _sha256_file(path) != digest:
            return False
        real_deps.append(path)
    if build.shadow_probes(real_deps) != manifest["probes"]:
        return False
    blob = _blob_path(cas, _EMPTY_SHA256)
    if not os.path.isfile(blob) or _sha256_file(blob) != _EMPTY_SHA256:
        return False
    _cas_used(key, _EMPTY_SHA256)
    return True


def _store_check(cas: str, build: _Build, key: str, deps: Sequence[str]) -> bool:
    roots = build.user_roots()
    tokens = _UNCACHEABLE + (_NAMES_ITSELF if build.work is not None else ())
    entries: dict[str, str] = {}
    for dep in deps:
        name = build.norm_path(dep)
        if name in entries:
            continue
        with open(dep, "rb") as f:
            data = f.read()
        entries[name] = hashlib.sha256(data).hexdigest()
        a = os.path.normcase(os.path.abspath(dep))
        if any(a.startswith(r + os.sep) for r in roots) and any(t in data for t in tokens):
            return False
    blob = _blob_path(cas, _EMPTY_SHA256)
    os.makedirs(os.path.dirname(blob), exist_ok=True)
    if not (os.path.isfile(blob) and _sha256_file(blob) == _EMPTY_SHA256):
        _atomic_write(blob, data=b"")
    manifest = {
        "schema": CAS_SCHEMA,
        "key": key,
        "deps": sorted([k, v] for k, v in entries.items()),
        "probes": build.shadow_probes(list(deps)),
        "blob": _EMPTY_SHA256,
    }
    mpath = _manifest_path(cas, key)
    os.makedirs(os.path.dirname(mpath), exist_ok=True)
    _atomic_write(mpath, json.dumps(manifest, sort_keys=True).encode())
    _cas_used(key, _EMPTY_SHA256)
    return True


def cas_syntax_check(
    cmd: Sequence[str],
    *,
    work: str | Path | None = None,
    run: Callable[[list[str]], tuple[int, str]] = _default_run,
) -> tuple[int, str, str]:
    """Run a `-fsyntax-only` compiler check through ZAN_CPP_CAS_DIR with the same input/header invalidation
    contract as `cas_build`. Only a clean (rc=0, empty output) check is cached."""
    cas = os.environ.get(CAS_DIR_ENV)
    if not cas:
        rc, output = run(list(cmd))
        return rc, output, "bypass"
    build = _Build(cmd, "", work)
    if not build.eligible():
        rc, output = run(list(cmd))
        _cas_record("fail" if rc != 0 else "bypass")
        return rc, output, "fail" if rc != 0 else "bypass"
    key = None
    try:
        key = build.key()
        if _lookup_check(cas, build, key):
            _cas_record("hit")
            return 0, "", "hit"
    except _CAS_ERRORS:
        key = key if isinstance(key, str) else None
    fd, depfile = tempfile.mkstemp(suffix=".d")
    os.close(fd)
    try:
        rc, output = run([*build.cmd, "-MD", "-MF", depfile])
        if rc != 0:
            _cas_record("fail")
            return rc, output, "fail"
        kind = "bypass"
        if not output:
            try:
                deps = _scan_deps(build, depfile, run) if key else None
                if deps and _store_check(cas, build, key, deps):
                    kind = "miss"
            except _CAS_ERRORS:
                kind = "bypass"
        _cas_record(kind)
        return rc, output, kind
    finally:
        try:
            os.remove(depfile)
        except OSError:
            pass


def cas_check_call(
    cmd: Sequence[str],
    out: str | Path,
    *,
    work: str | Path | None = None,
) -> str:
    """Compile `cmd` -> `out` via `cas_build`, raising `CalledProcessError` on non-zero exit."""
    rc, _, kind = cas_build(cmd, out, work=work)
    if rc != 0:
        raise subprocess.CalledProcessError(rc, list(cmd))
    return kind


def cas_build(
    cmd: Sequence[str],
    out: str | Path,
    *,
    work: str | Path | None = None,
    run: Callable[[list[str]], tuple[int, str]] = _default_run,
) -> tuple[int, str, str]:
    """Run compiler command `cmd` (which writes `out`) through the CAS in ZAN_CPP_CAS_DIR: (rc, output, kind),
    kind one of CAS_KINDS. Without ZAN_CPP_CAS_DIR it runs `cmd` as it is. Only a build that exited 0 is kept."""
    cas = os.environ.get(CAS_DIR_ENV)
    if not cas:
        rc, output = run(list(cmd))
        return rc, output, "bypass"
    build = _Build(cmd, out, work)
    if not build.eligible():
        rc, output = run(list(cmd))
        _cas_record("fail" if rc != 0 else "bypass")
        return rc, output, "fail" if rc != 0 else "bypass"
    key = None
    try:
        key = build.key()
        if _lookup(cas, build, key):
            _cas_record("hit")
            return 0, "", "hit"
    except _CAS_ERRORS:
        key = key if isinstance(key, str) else None
    fd, depfile = tempfile.mkstemp(suffix=".d")
    os.close(fd)
    try:
        rc, output = run([*build.cmd, "-MD", "-MF", depfile])
        if rc != 0:
            _cas_record("fail")
            return rc, output, "fail"
        kind = "bypass"
        try:
            deps = _scan_deps(build, depfile, run) if key else None
            if deps and _store(cas, build, key, deps):
                kind = "miss"
        except _CAS_ERRORS:
            kind = "bypass"
        _cas_record(kind)
        return rc, output, kind
    finally:
        try:
            os.remove(depfile)
        except OSError:
            pass


def cas_prune_unused(cas: str | Path, stats_dir: str | Path) -> tuple[int, int, int]:
    """After a whole run, delete every entry and binary that run did not use (the `used.<key>.<blob>` marks it left
    in `stats_dir`) and any leftover temporary file. With no marks, or a mark that could not be written
    (`used_error`), it deletes nothing. Returns (entries removed, binaries removed, bytes kept)."""
    keys: set[str] = set()
    blobs: set[str] = set()
    try:
        names = os.listdir(stats_dir)
        if "used_error" in names or _USED_MARK_FAILED.is_set():
            return 0, 0, 0
        for name in names:
            parts = name.split(".")
            if len(parts) == 3 and parts[0] == "used" and _is_digest(parts[1]) and _is_digest(parts[2]):
                keys.add(parts[1])
                blobs.add(parts[2])
    except OSError:
        return 0, 0, 0
    if not keys:
        return 0, 0, 0
    removed_m = removed_b = kept = 0
    for sub, wanted in (("m", keys), ("b", blobs)):
        for root, _, names in os.walk(os.path.join(str(cas), "v1", sub)):
            for name in names:
                p = os.path.join(root, name)
                stem = name[:-5] if sub == "m" and name.endswith(".json") else name
                try:
                    if name.endswith(".tmp") or stem not in wanted:
                        os.remove(p)
                        if sub == "m":
                            removed_m += 1
                        else:
                            removed_b += 1
                    else:
                        kept += os.path.getsize(p)
                except OSError:
                    pass
    return removed_m, removed_b, kept


def with_probes(primary: str, **probes: str) -> str:
    """Run each namespaced fixture before the main harness, sharing one compiler/linker invocation."""
    entry = "int main() {"
    assert primary.count(entry) == 1
    calls = "".join(f"\n  if (int rc = {name}::Run()) return rc;" for name in probes)
    return "\n".join([*probes.values(), primary.replace(entry, entry + calls)])


def compile_and_run(
    code: str,
    name: str,
    *,
    tmp_dir: Path | None = None,
    prefix: str | None = None,
    suffix: str = ".cc",
    include_overlay: bool = True,
    include_dirs: Sequence[Path | str] = (),
    extra_sources: Sequence[Path | str] = (),
    extra_flags: Sequence[str] = (),
    defines: Sequence[str] = (),
    args: Sequence[str] = (),
    sanitize: bool = True,
    unsafe_buffer_usage: bool = False,
    mock_headers: Mapping[str, str] | None = None,
    capture_output: bool = False,
    cxx: str | None = None,
) -> str:
    compiler = cxx or cxx_compiler()

    def _run_in(work: Path) -> str:
        cmd: list[str] = [*cxx_command(compiler), "-std=c++20", "-Wall", "-Wextra", "-Werror"]
        if unsafe_buffer_usage and is_clang(compiler):
            cmd.append("-Wunsafe-buffer-usage")
        cmd.extend(extra_flags)
        cmd.extend(f"-D{d}" for d in defines)
        if sanitize:
            cmd.extend(sanitizer_flags())
        if mock_headers:
            mocks_dir = work / "mocks"
            for rel, content in mock_headers.items():
                hdr = mocks_dir / rel
                hdr.parent.mkdir(parents=True, exist_ok=True)
                hdr.write_text(content, encoding="utf-8")
            cmd.append(f"-I{mocks_dir}")
        cmd.extend(f"-I{d}" for d in include_dirs)
        if include_overlay:
            cmd.append(f"-I{OVERLAY_DIR}")
        src_path = work / f"{name}{suffix}"
        exe_path = work / exe_name(name)
        src_path.write_text(code, encoding="utf-8")
        cmd.extend(str(s) for s in extra_sources)
        cmd.extend([str(src_path), "-o", str(exe_path)])
        rc, _, _ = cas_build(cmd, exe_path, work=work)
        if rc != 0:
            raise subprocess.CalledProcessError(rc, cmd)
        if capture_output:
            proc = subprocess.run(
                [str(exe_path), *args], check=True, capture_output=True, text=True
            )
            return proc.stdout
        subprocess.run([str(exe_path), *args], check=True)
        return ""

    if tmp_dir is not None:
        return _run_in(Path(tmp_dir))
    with tempfile.TemporaryDirectory(prefix=prefix or f"zan_{name}_") as td:
        return _run_in(Path(td))
