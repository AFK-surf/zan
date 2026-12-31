#!/usr/bin/env python3
"""Shared stdlib-only harness for C++20 host-extraction tests under ui/scripts/."""

from __future__ import annotations

import argparse
from collections.abc import Callable, Mapping, Sequence
import contextlib
import errno
from functools import lru_cache
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

REPO_ROOT = Path(__file__).resolve().parents[2]
OVERLAY_DIR = REPO_ROOT / "engine/overlay"
ZAN_DIR = OVERLAY_DIR / "chrome/browser/ui/zan"


_SCRIPT_DIR = str(Path(__file__).resolve().parent)
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)
from win_subprocess import (
    _PENDING_CLEANUP_DIRS,
    _PENDING_CLEANUP_LOCK,
    _cleanup_pending_dirs,
    _read_bounded_bytes,
    run_capture,
    run_capture_bytes,
)


def cxx_compiler(default: str = "clang++") -> str:
    return os.environ.get("CXX") or default


COMPILER_VERSION_TIMEOUT_ENV = "ZAN_CPP_COMPILER_VERSION_TIMEOUT_SECS"
DEFAULT_COMPILER_VERSION_TIMEOUT_SECS = 30.0
PROCESS_TREE_OWNED_ENV = "ZAN_CI_PROCESS_TREE_OWNED"


def _compiler_version_timeout() -> float:
    raw = os.environ.get(COMPILER_VERSION_TIMEOUT_ENV)
    if raw is None or not raw.strip():
        return DEFAULT_COMPILER_VERSION_TIMEOUT_SECS
    try:
        value = float(raw.strip())
    except ValueError as exc:
        raise ValueError(f"Invalid {COMPILER_VERSION_TIMEOUT_ENV}={raw!r}: expected a positive finite number") from exc
    if not math.isfinite(value) or value <= 0:
        raise ValueError(f"Invalid {COMPILER_VERSION_TIMEOUT_ENV}={raw!r}: expected a positive finite number")
    return value


_PROBE_CTX = threading.local()
_PROBE_UNSET = object()
_ORIG_SUBPROCESS_RUN = subprocess.run


class ProbeCancelledError(RuntimeError):
    """Raised when a bounded compiler probe is cancelled via cancel_event."""


@contextlib.contextmanager
def cancel_context(cancel_event: threading.Event | None):
    prev = getattr(_PROBE_CTX, "cancel_event", _PROBE_UNSET)
    if cancel_event is not None:
        _PROBE_CTX.cancel_event = cancel_event
    try:
        yield
    finally:
        if prev is _PROBE_UNSET:
            if hasattr(_PROBE_CTX, "cancel_event"):
                delattr(_PROBE_CTX, "cancel_event")
        else:
            _PROBE_CTX.cancel_event = prev


class _PchTimeoutError(RuntimeError):
    def __init__(self, rc: int, output: str) -> None:
        super().__init__(output)
        self.rc = rc
        self.output = output


@contextlib.contextmanager
def deadline_context(deadline: float | None):
    prev = getattr(_PROBE_CTX, "deadline", _PROBE_UNSET)
    if deadline is not None:
        _PROBE_CTX.deadline = deadline
    try:
        yield
    finally:
        if prev is _PROBE_UNSET:
            if hasattr(_PROBE_CTX, "deadline"):
                delattr(_PROBE_CTX, "deadline")
        else:
            _PROBE_CTX.deadline = prev


def _probe_pgid_alive(pgid: int) -> bool:
    if pgid <= 0:
        return False
    try:
        os.killpg(pgid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def _kill_probe_tree(proc: subprocess.Popen[bytes], *, isolate_pg: bool = True) -> None:
    if os.name == "nt":
        if proc.poll() is None:
            try:
                subprocess.run(
                    ["taskkill", "/T", "/F", "/PID", str(proc.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    check=False,
                    timeout=15,
                )
            except (OSError, subprocess.SubprocessError):
                pass
            if proc.poll() is None:
                try:
                    proc.kill()
                except OSError:
                    pass
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass
        return
    if not isolate_pg:
        if proc.poll() is None:
            try:
                proc.terminate()
            except OSError:
                pass
            try:
                proc.wait(timeout=0.3)
            except subprocess.TimeoutExpired:
                pass
        if proc.poll() is None:
            try:
                proc.kill()
            except OSError:
                pass
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass
        return
    pgid = proc.pid
    if pgid > 0:
        try:
            os.killpg(pgid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        except PermissionError:
            if proc.poll() is None:
                try:
                    proc.terminate()
                except OSError:
                    pass
        if proc.poll() is None:
            try:
                proc.wait(timeout=0.3)
            except subprocess.TimeoutExpired:
                pass
        if _probe_pgid_alive(pgid):
            try:
                os.killpg(pgid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            except PermissionError:
                if proc.poll() is None:
                    try:
                        proc.kill()
                    except OSError:
                        pass
            deadline = time.monotonic() + 1.0
            while time.monotonic() < deadline and _probe_pgid_alive(pgid):
                time.sleep(0.02)
    if proc.poll() is None:
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            pass


def _format_timeout_expired(exc: subprocess.TimeoutExpired) -> str:
    chunks: list[str] = []
    for part in (exc.output, exc.stderr):
        if isinstance(part, bytes):
            part = part.decode("utf-8", errors="replace")
        if isinstance(part, str) and part:
            chunks.append(part if part.endswith("\n") else part + "\n")
    text = "".join(chunks)
    if "TIMEOUT:" not in text:
        cmd_str = " ".join(str(x) for x in exc.cmd) if isinstance(exc.cmd, (list, tuple)) else str(exc.cmd)
        text += f"TIMEOUT: {cmd_str} exceeded {exc.timeout:.1f}s\n"
    return text


def _run_compiler_version(
    compiler: str,
    *,
    cancel_event: threading.Event | None = None,
) -> subprocess.CompletedProcess[str]:
    ev = cancel_event if cancel_event is not None else getattr(_PROBE_CTX, "cancel_event", None)
    if ev is not None and ev.is_set():
        raise ProbeCancelledError(f"compiler probe cancelled before start: {compiler}")
    cmd = [compiler, "--version"]
    base_timeout = _compiler_version_timeout()
    ctx_deadline: float | None = getattr(_PROBE_CTX, "deadline", None)
    if ctx_deadline is not None:
        remaining = ctx_deadline - time.monotonic()
        if remaining <= 0:
            raise subprocess.TimeoutExpired(
                cmd, base_timeout, output="", stderr=f"TIMEOUT: {' '.join(cmd)} exceeded shared deadline\n",
            )
        timeout = min(base_timeout, max(0.05, remaining))
    else:
        timeout = base_timeout
    if subprocess.run is not _ORIG_SUBPROCESS_RUN:
        return run_capture(
            cmd,
            merge_stderr=False,
            prefix="zan_cc_ver_",
            runner=lambda *a, **kw: subprocess.run(*a, timeout=timeout, **kw),
        )
    isolate_pg = (os.name != "nt") and (ev is not None or os.environ.get(PROCESS_TREE_OWNED_ENV) != "1")
    tmp_dir = tempfile.mkdtemp(prefix="zan_cc_ver_")
    out_path = os.path.join(tmp_dir, "out.log")
    err_path = os.path.join(tmp_dir, "err.log")
    popen_kwargs: dict[str, object] = {}
    if os.name == "nt":
        popen_kwargs["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP
    elif isolate_pg:
        popen_kwargs["start_new_session"] = True
    timed_out = False
    cancelled = False
    rc = 1
    try:
        with open(out_path, "wb") as out_f, open(err_path, "wb") as err_f:
            proc = subprocess.Popen(cmd, stdout=out_f, stderr=err_f, **popen_kwargs)
            deadline = time.monotonic() + timeout
            try:
                while True:
                    polled = proc.poll()
                    if polled is not None:
                        rc = polled
                        break
                    if ev is not None and ev.is_set():
                        cancelled = True
                        break
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        timed_out = True
                        break
                    try:
                        rc = proc.wait(timeout=min(0.05, remaining))
                        break
                    except subprocess.TimeoutExpired:
                        pass
                if cancelled or timed_out:
                    _kill_probe_tree(proc, isolate_pg=isolate_pg)
            except BaseException:
                _kill_probe_tree(proc, isolate_pg=isolate_pg)
                raise
        stdout = _read_bounded_bytes(out_path, os.path.getsize(out_path)).decode("utf-8", errors="replace")
        stderr = _read_bounded_bytes(err_path, os.path.getsize(err_path)).decode("utf-8", errors="replace")
    finally:
        try:
            shutil.rmtree(tmp_dir)
        except OSError:
            with _PENDING_CLEANUP_LOCK:
                _PENDING_CLEANUP_DIRS.add(tmp_dir)
    if cancelled:
        raise ProbeCancelledError(f"compiler probe cancelled: {compiler}")
    if timed_out:
        raise subprocess.TimeoutExpired(cmd, timeout, output=stdout, stderr=stderr)
    return subprocess.CompletedProcess(cmd, rc, stdout, stderr)


@lru_cache(maxsize=8)
def _compiler_version_cached(compiler: str, path_env: str) -> subprocess.CompletedProcess[str]:
    return _run_compiler_version(compiler)


def _compiler_version(
    compiler: str,
    path_env: str,
    *,
    cancel_event: threading.Event | None = None,
) -> subprocess.CompletedProcess[str]:
    if cancel_event is not None:
        with cancel_context(cancel_event):
            return _compiler_version_cached(compiler, path_env)
    return _compiler_version_cached(compiler, path_env)


_compiler_version.cache_clear = _compiler_version_cached.cache_clear  # type: ignore[attr-defined]
_compiler_version.cache_info = _compiler_version_cached.cache_info  # type: ignore[attr-defined]


def is_clang(compiler: str, *, propagate_timeout: bool = False) -> bool:
    try:
        proc = _compiler_version(compiler, os.environ.get("PATH", ""))
    except subprocess.TimeoutExpired:
        if propagate_timeout:
            raise
        return False
    except (OSError, ProbeCancelledError):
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
PCH_DIR_ENV = "ZAN_CPP_PCH_DIR"
CAS_KINDS = ("hit", "miss", "bypass", "fail")
# What else decides what the compiler and linker see.
CAS_ENV_VARS = (
    "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "OBJCPLUS_INCLUDE_PATH",
    "INCLUDE", "LIB", "LIBPATH", "SDKROOT",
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
    return {"path": path, "realpath": real, "size": st.st_size, "sha256": _sha256_file(real)}


@lru_cache(maxsize=8)
def _compiler_identity(compiler: str, path_env: str) -> dict[str, object]:
    ident = _file_identity(shutil.which(compiler) or compiler) or {}
    proc = _compiler_version(compiler, path_env)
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


def toolchain_id(compiler: str = "clang++") -> str:
    """Cache-key-safe toolchain slot derived from the same compiler/linker identities as `_Build.key()`."""
    path_env = os.environ.get("PATH", "")
    try:
        comp: dict[str, object] = _compiler_identity(compiler, path_env)
    except OSError:
        try:
            proc = _compiler_version(compiler, path_env)
            comp = {"unreadable": True, "version": proc.stdout + proc.stderr, "rc": proc.returncode}
        except (OSError, subprocess.SubprocessError, ProbeCancelledError):
            comp = {"unreadable": True, "compiler": compiler}
    lflags = linker_flags(compiler)
    fuse_ld = next((a.split("=", 1)[1] for a in reversed(lflags) if a.startswith("-fuse-ld=")), None)

    def _safe_linker(name: str | None) -> object:
        try:
            return _linker_identity(compiler, name, path_env)
        except OSError:
            return {"unreadable": name or "default"}

    digest = hashlib.sha256(
        json.dumps(
            {
                "compiler": comp,
                "linker_flags": lflags,
                "link_preferred": _safe_linker(fuse_ld),
                "link_default": _safe_linker(None),
            },
            sort_keys=True,
        ).encode()
    ).hexdigest()[:12]
    first_line = str(comp.get("version", "")).splitlines()[:1]
    label = re.sub(r"[^A-Za-z0-9._-]+", "-", first_line[0] if first_line else compiler).strip("-")[:64].strip("-") or "toolchain"
    return f"{label}-{digest}"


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
_UNCACHED_ENV = (
    "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "OBJCPLUS_INCLUDE_PATH",
    "LDFLAGS", "CLANG_CONFIG_FILE",
)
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

    def norm_path(self, path: str, *, real_work: str | None = None) -> str:
        """A file's name with a scratch-directory prefix (however the compiler spells it) as <WORK>/..."""
        if self.work:
            a = os.path.normcase(os.path.abspath(path))
            w = os.path.normcase(os.path.abspath(self.work))
            if a == w or a.startswith(w + os.sep):
                return WORK_TOKEN + a[len(w):].replace(os.sep, "/")
            ra = os.path.normcase(os.path.realpath(path))
            rw = real_work or os.path.normcase(os.path.realpath(self.work))
            if ra == rw or ra.startswith(rw + os.sep):
                return WORK_TOKEN + ra[len(rw):].replace(os.sep, "/")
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
        # Several dependency suffixes can produce the same candidate. Deduplicate
        # exact spellings only: collapsing ".." before exists() can cross symlinks.
        candidates: set[str] = set()
        for dep in deps:
            parts = _split_parts(dep)
            # A relative name can be found whole; an absolute one from below its root or drive.
            longest = len(parts) - 1 if os.path.isabs(dep) or (parts and parts[0].endswith(":")) else len(parts)
            for k in range(1, longest + 1):
                tail = parts[-k:]
                for d in by_top.get(os.path.normcase(tail[0]), ()):
                    candidates.add(os.path.join(d, *tail))
        existing = {os.path.abspath(p) for p in candidates if os.path.exists(p)}
        real_work = os.path.normcase(os.path.realpath(self.work)) if self.work else None
        return sorted({os.path.normcase(self.norm_path(p, real_work=real_work)) for p in existing})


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


_CAS_MISS_REASONS = ("no_manifest", "bad_manifest", "dep_mismatch", "probe_mismatch", "blob_mismatch", "out_mismatch")


def _cas_miss_reason(reason: str, detail: str | None = None) -> None:
    stats = _stats_dir()
    if not stats:
        return
    try:
        path = os.path.join(stats, f"reason.{reason}.{os.getpid()}.{threading.get_ident()}.{time.monotonic_ns()}")
        Path(path).write_bytes((detail or "").encode("utf-8", "replace"))
    except OSError:
        pass


def cas_summary(stats_dir: str | Path | None) -> str:
    if not os.environ.get(CAS_DIR_ENV) or not stats_dir:
        return "cpp_cas off"
    c = cas_stats(stats_dir)
    return " ".join(["cpp_cas", *(f"{k}={c[k]}" for k in CAS_KINDS)])


def cas_miss_summary(stats_dir: str | Path | None) -> str:
    if not os.environ.get(CAS_DIR_ENV) or not stats_dir:
        return ""
    counts: dict[str, int] = {}
    first_dep: str | None = None
    try:
        names = sorted(os.listdir(stats_dir))
    except OSError:
        return ""
    for name in names:
        parts = name.split(".", 2)
        if len(parts) < 3 or parts[0] != "reason":
            continue
        reason = parts[1]
        counts[reason] = counts.get(reason, 0) + 1
        if reason == "dep_mismatch" and first_dep is None:
            with contextlib.suppress(OSError):
                first_dep = Path(stats_dir, name).read_text(encoding="utf-8", errors="replace").strip() or None
    if not counts:
        return ""
    order = [*_CAS_MISS_REASONS, *(r for r in sorted(counts) if r not in _CAS_MISS_REASONS)]
    items = [f"{r}={counts[r]} (first={first_dep})" if r == "dep_mismatch" and first_dep else f"{r}={counts[r]}"
             for r in order if r in counts]
    return "miss_reasons: " + ", ".join(items)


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


def _sha256_file_or_none(path: str | Path) -> str | None:
    try:
        return _sha256_file(path)
    except OSError:
        return None


def _lookup_verified(
    cas: str, build: _Build, key: str, *, expected_blob: str | None = None, miss_reason: list[str | None] | None = None
) -> tuple[str, str] | None:
    def reject(reason: str, detail: str | None = None) -> None:
        if miss_reason is not None:
            miss_reason[:] = [reason, detail]

    mpath = _manifest_path(cas, key)
    if not os.path.isfile(mpath):
        return reject("no_manifest")
    try:
        with open(mpath, encoding="utf-8") as f:
            manifest = json.load(f)
    except (OSError, ValueError):
        return reject("bad_manifest")
    if not _valid_manifest(manifest, key) or (expected_blob is not None and manifest["blob"] != expected_blob):
        return reject("bad_manifest")
    real_deps = []
    for name, digest in manifest["deps"]:
        path = build.denorm(name)
        if _sha256_file_or_none(path) != digest:
            return reject("dep_mismatch", name)
        real_deps.append(path)
    if build.shadow_probes(real_deps) != manifest["probes"]:
        return reject("probe_mismatch")
    blob_digest = manifest["blob"]
    blob = _blob_path(cas, blob_digest)
    if not os.path.isfile(blob) or _sha256_file_or_none(blob) != blob_digest:
        return reject("blob_mismatch")
    return blob_digest, blob


def _lookup(cas: str, build: _Build, key: str, miss_reason: list[str | None] | None = None) -> bool:
    """Copy the cached binary to `build.out` when the entry for `key` still holds; False on any doubt."""
    verified = _lookup_verified(cas, build, key, miss_reason=miss_reason)
    if verified is None:
        return False
    blob_digest, blob = verified
    try:
        out_dir = os.path.dirname(build.out)
        if out_dir:
            os.makedirs(out_dir, exist_ok=True)
        # Never run a binary in the cache itself: a running .exe is locked on Windows. Run a copy.
        shutil.copy2(blob, build.out)
        if os.name != "nt":
            os.chmod(build.out, os.stat(build.out).st_mode | 0o111)
        out_ok = _sha256_file(build.out) == blob_digest
    except OSError:
        out_ok = False
    if not out_ok:
        if miss_reason is not None:
            miss_reason[:] = ["out_mismatch", None]
        return False
    _cas_used(key, blob_digest)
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

# Strict-subset precompiled header (PCH) profiles: a TU only uses a profile when EVERY header in the profile
# appears as an unconditional `#include <...>` in its leading preamble (zero hidden includes, zero semantic change).
_PCH_PROFILES: tuple[tuple[str, tuple[str, ...]], ...] = (
    ("stubs_std", (
        "algorithm", "cassert", "cstdint", "cstdio", "cstdlib", "functional", "iostream",
        "map", "memory", "optional", "set", "string", "utility", "variant", "vector",
    )),
    ("io_sv", ("iostream", "string", "vector")),
    ("alg_str_vec", ("algorithm", "string", "string_view", "vector")),
    ("sv", ("string", "vector")),
)
_PCH_LOCK = threading.Lock()
_PCH_KEY_LOCKS: dict[str, threading.Lock] = {}
_PCH_FAILED: set[str] = set()
_PCH_SKIP_FLAGS = ("-D", "-U", "-include", "-imacros", "-include-pch", "-nostdinc", "-fno-exceptions", "-fno-rtti")
_PCH_PAIR_FLAGS = ("-o", "-MF", "-MT", "-MQ", "-x", "-I", "-iquote", "-isystem", "-idirafter", "-arch", "-isysroot", "-framework")
_PCH_KEEP_PAIR_FLAGS = ("-arch", "-isysroot")


def _extract_safe_top_includes(src_path: str) -> set[str]:
    """Unconditional `#include <...>` names in `src_path`'s leading preamble (before any code or non-guard #define)."""
    try:
        with open(src_path, encoding="utf-8", errors="replace") as f:
            lines = f.readlines()
    except OSError:
        return set()
    incs: set[str] = set()
    in_block_comment = False
    guard_pending: str | None = None
    saw_guard = False
    for raw in lines:
        s = raw.strip()
        if in_block_comment:
            end = s.find("*/")
            if end == -1:
                continue
            s = s[end + 2:].strip()
            in_block_comment = False
        while s.startswith("/*"):
            end = s.find("*/", 2)
            if end == -1:
                in_block_comment = True
                s = ""
                break
            s = s[end + 2:].strip()
        if not s or s.startswith("//") or s.startswith("#pragma"):
            continue
        if guard_pending is not None:
            parts = s.split()
            if len(parts) >= 2 and parts[0] == "#define" and parts[1] == guard_pending:
                guard_pending = None
                saw_guard = True
                continue
            break
        if not saw_guard and not incs and s.startswith("#ifndef "):
            parts = s.split()
            if len(parts) == 2:
                guard_pending = parts[1]
                continue
            break
        if s.startswith("#"):
            rest = s[1:].lstrip()
            if rest.startswith("include"):
                arg = rest[len("include"):].strip()
                if arg.startswith("<") and ">" in arg:
                    incs.add(arg[1:arg.index(">")])
                    continue
            break
        break
    return incs


def _pch_flags_and_sources(
    cmd: Sequence[str],
    out: str,
    *,
    propagate_timeout: bool = False,
) -> tuple[list[str], list[str]] | None:
    """Return `(pch_build_flags, cpp_sources)` when `cmd` is eligible for a strict-subset Clang PCH, else None."""
    if not cmd or not is_clang(cmd[0], propagate_timeout=propagate_timeout):
        return None
    flags: list[str] = []
    sources: list[str] = []
    explicit_lang: str | None = None
    i = 1
    n = len(cmd)
    while i < n:
        arg = cmd[i]
        if any(arg == f or arg.startswith(f) for f in _PCH_SKIP_FLAGS):
            return None
        if arg == "-x" and i + 1 < n:
            explicit_lang = cmd[i + 1]
            i += 2
            continue
        if arg.startswith("-x") and len(arg) > 2:
            explicit_lang = arg[2:]
            i += 1
            continue
        if arg in _PCH_PAIR_FLAGS and i + 1 < n:
            if arg in _PCH_KEEP_PAIR_FLAGS:
                flags.extend([arg, cmd[i + 1]])
            i += 2
            continue
        if (
            arg.startswith(("-I", "-iquote", "-isystem", "-idirafter", "-fuse-ld=", "-Wl,", "-W", "-L", "-l"))
            or arg in ("-fsyntax-only", "-c", "-MD", "-MMD")
        ):
            i += 1
            continue
        if arg.startswith("-"):
            flags.append(arg)
            i += 1
            continue
        if arg != out:
            sources.append(arg)
        i += 1
    if not sources:
        return None
    for src in sources:
        if explicit_lang is not None:
            if explicit_lang != "c++":
                return None
        elif not src.lower().endswith((".cc", ".cpp", ".cxx")):
            return None
        if not os.path.isfile(src):
            return None
    return flags, sources


def _ensure_pch(
    cmd: Sequence[str],
    out: str,
    *,
    run: Callable[[list[str]], tuple[int, str]] = _default_run,
) -> tuple[str, str] | None:
    """Return `(pch_path, hdr_path)` for `cmd` when ZAN_CPP_PCH_DIR is set and a strict-subset profile matches."""
    pch_dir = os.environ.get(PCH_DIR_ENV)
    if not pch_dir:
        return None
    deadline: float | None = getattr(_PROBE_CTX, "deadline", None)
    try:
        parsed = _pch_flags_and_sources(cmd, out, propagate_timeout=deadline is not None)
    except subprocess.TimeoutExpired as exc:
        raise _PchTimeoutError(124, _format_timeout_expired(exc)) from exc
    if parsed is None:
        return None
    flags, sources = parsed
    incs = _extract_safe_top_includes(sources[0])
    for src in sources[1:]:
        if not incs:
            return None
        incs &= _extract_safe_top_includes(src)
    if not incs:
        return None
    chosen: tuple[str, tuple[str, ...]] | None = None
    for prof_name, headers in _PCH_PROFILES:
        if all(h in incs for h in headers):
            chosen = (prof_name, headers)
            break
    if chosen is None:
        return None
    prof_name, headers = chosen
    try:
        compiler_ident = _compiler_identity(cmd[0], os.environ.get("PATH", ""))
    except subprocess.TimeoutExpired as exc:
        if deadline is not None:
            raise _PchTimeoutError(124, _format_timeout_expired(exc)) from exc
        return None
    except OSError:
        return None
    key_blob = json.dumps({
        "compiler": compiler_ident,
        "flags": flags,
        "profile": prof_name,
        "headers": headers,
    }, sort_keys=True)
    key = hashlib.sha256(key_blob.encode()).hexdigest()[:24]
    with _PCH_LOCK:
        if key in _PCH_FAILED:
            return None
        key_lock = _PCH_KEY_LOCKS.setdefault(key, threading.Lock())
    hdr_path = os.path.join(pch_dir, f"{prof_name}_{key}.h")
    pch_path = os.path.join(pch_dir, f"{prof_name}_{key}.h.pch")
    if os.path.isfile(pch_path) and os.path.isfile(hdr_path):
        return pch_path, hdr_path
    if deadline is not None:
        rem = deadline - time.monotonic()
        if rem <= 0 or not key_lock.acquire(timeout=max(0.01, rem)):
            raise _PchTimeoutError(124, f"TIMEOUT: waiting for PCH lock ({prof_name}_{key})\n")
    else:
        key_lock.acquire()
    try:
        if os.path.isfile(pch_path) and os.path.isfile(hdr_path):
            return pch_path, hdr_path
        lock_fh = None
        try:
            os.makedirs(pch_dir, exist_ok=True)
            if os.name != "nt":
                import fcntl
                lock_fh = open(os.path.join(pch_dir, f".{prof_name}_{key}.lock"), "wb")
                if deadline is not None:
                    while True:
                        try:
                            fcntl.flock(lock_fh.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                            break
                        except BlockingIOError:
                            rem = deadline - time.monotonic()
                            if rem <= 0:
                                raise _PchTimeoutError(124, f"TIMEOUT: waiting for PCH file lock ({prof_name}_{key})\n")
                            time.sleep(min(0.05, max(0.005, rem)))
                else:
                    fcntl.flock(lock_fh.fileno(), fcntl.LOCK_EX)
                if os.path.isfile(pch_path) and os.path.isfile(hdr_path):
                    return pch_path, hdr_path
            if not os.path.isfile(hdr_path):
                hdr_content = "#pragma once\n" + "".join(f"#include <{h}>\n" for h in headers)
                try:
                    fd_h = os.open(hdr_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
                    try:
                        os.write(fd_h, hdr_content.encode("utf-8"))
                    finally:
                        os.close(fd_h)
                except FileExistsError:
                    pass
                except OSError:
                    if not os.path.isfile(hdr_path):
                        raise
            tmp_pch = f"{pch_path}.{os.getpid()}.{threading.get_ident()}.tmp"
            pch_cmd = [cmd[0], *flags, "-x", "c++-header", hdr_path, "-o", tmp_pch]
            try:
                if run is not _default_run:
                    pch_rc, pch_out = run(pch_cmd)
                elif deadline is not None:
                    rem = deadline - time.monotonic()
                    if rem <= 0:
                        raise _PchTimeoutError(124, f"TIMEOUT: {' '.join(pch_cmd)}\n")
                    try:
                        proc = run_capture(pch_cmd, prefix="zan_pch_", timeout=max(0.05, rem))
                        pch_rc, pch_out = proc.returncode, proc.stdout or ""
                    except subprocess.TimeoutExpired as exc:
                        partial = exc.output if isinstance(exc.output, str) else ""
                        if partial and not partial.endswith("\n"):
                            partial += "\n"
                        raise _PchTimeoutError(124, f"{partial}TIMEOUT: {' '.join(pch_cmd)}\n") from exc
                else:
                    proc = run_capture(pch_cmd, prefix="zan_pch_")
                    pch_rc, pch_out = proc.returncode, proc.stdout or ""
                if pch_rc != 0:
                    if pch_rc == 124 and (deadline is not None or "TIMEOUT:" in pch_out):
                        raise _PchTimeoutError(pch_rc, pch_out)
                    if os.path.isfile(pch_path) and os.path.isfile(hdr_path):
                        return pch_path, hdr_path
                    with _PCH_LOCK:
                        _PCH_FAILED.add(key)
                    return None
                try:
                    os.replace(tmp_pch, pch_path)
                except OSError:
                    if os.path.isfile(pch_path) and os.path.isfile(hdr_path):
                        return pch_path, hdr_path
                    raise
            finally:
                try:
                    os.remove(tmp_pch)
                except OSError:
                    pass
            return pch_path, hdr_path
        except OSError:
            if os.path.isfile(pch_path) and os.path.isfile(hdr_path):
                return pch_path, hdr_path
            with _PCH_LOCK:
                _PCH_FAILED.add(key)
            return None
        finally:
            if lock_fh is not None:
                try:
                    lock_fh.close()
                except OSError:
                    pass
    finally:
        key_lock.release()


def _with_pch_cmd(cmd: Sequence[str], pch_path: str) -> list[str]:
    return [cmd[0], "-include-pch", pch_path, *cmd[1:]]


def _filter_pch_dep(deps: list[str] | None, pch: tuple[str, str] | None) -> list[str] | None:
    if not deps or not pch:
        return deps
    drop = {os.path.normcase(os.path.abspath(p)) for p in pch if p}
    return [d for d in deps if os.path.normcase(os.path.abspath(d)) not in drop]


def _lookup_check(cas: str, build: _Build, key: str, miss_reason: list[str | None] | None = None) -> bool:
    """Return True when a prior zero-output syntax check for `key` still holds; False on any doubt."""
    if _lookup_verified(cas, build, key, expected_blob=_EMPTY_SHA256, miss_reason=miss_reason) is None:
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
        try:
            pch = _ensure_pch(cmd, "", run=run)
        except _PchTimeoutError as exc:
            return exc.rc, exc.output, "fail"
        rc, output = run(_with_pch_cmd(cmd, pch[0]) if pch else list(cmd))
        return rc, output, "bypass"
    build = _Build(cmd, "", work)
    if not build.eligible():
        rc, output = run(list(cmd))
        _cas_record("fail" if rc != 0 else "bypass")
        return rc, output, "fail" if rc != 0 else "bypass"
    key = None
    miss_reason: list[str | None] = []
    try:
        key = build.key()
        if _lookup_check(cas, build, key, miss_reason):
            _cas_record("hit")
            return 0, "", "hit"
    except subprocess.TimeoutExpired as exc:
        if getattr(_PROBE_CTX, "deadline", None) is not None:
            _cas_record("fail")
            return 124, _format_timeout_expired(exc), "fail"
        key = key if isinstance(key, str) else None
    except _CAS_ERRORS:
        key = key if isinstance(key, str) else None
    fd, depfile = tempfile.mkstemp(suffix=".d")
    os.close(fd)
    try:
        try:
            pch = _ensure_pch(build.cmd, "", run=run)
        except _PchTimeoutError as exc:
            _cas_record("fail")
            return exc.rc, exc.output, "fail"
        exec_cmd = _with_pch_cmd(build.cmd, pch[0]) if pch else list(build.cmd)
        rc, output = run([*exec_cmd, "-MD", "-MF", depfile])
        if rc != 0:
            _cas_record("fail")
            return rc, output, "fail"
        kind = "bypass"
        if not output:
            try:
                deps = _filter_pch_dep(_scan_deps(build, depfile, run) if key else None, pch)
                if deps and _store_check(cas, build, key, deps):
                    kind = "miss"
            except _CAS_ERRORS:
                kind = "bypass"
        _cas_record(kind)
        if kind == "miss" and miss_reason and miss_reason[0]:
            _cas_miss_reason(miss_reason[0], miss_reason[1])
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
        try:
            pch = _ensure_pch(cmd, str(out), run=run)
        except _PchTimeoutError as exc:
            return exc.rc, exc.output, "fail"
        rc, output = run(_with_pch_cmd(cmd, pch[0]) if pch else list(cmd))
        return rc, output, "bypass"
    build = _Build(cmd, out, work)
    if not build.eligible():
        rc, output = run(list(cmd))
        _cas_record("fail" if rc != 0 else "bypass")
        return rc, output, "fail" if rc != 0 else "bypass"
    key = None
    miss_reason: list[str | None] = []
    try:
        key = build.key()
        if _lookup(cas, build, key, miss_reason):
            _cas_record("hit")
            return 0, "", "hit"
    except subprocess.TimeoutExpired as exc:
        if getattr(_PROBE_CTX, "deadline", None) is not None:
            _cas_record("fail")
            return 124, _format_timeout_expired(exc), "fail"
        key = key if isinstance(key, str) else None
    except _CAS_ERRORS:
        key = key if isinstance(key, str) else None
    fd, depfile = tempfile.mkstemp(suffix=".d")
    os.close(fd)
    try:
        try:
            pch = _ensure_pch(build.cmd, build.out, run=run)
        except _PchTimeoutError as exc:
            _cas_record("fail")
            return exc.rc, exc.output, "fail"
        exec_cmd = _with_pch_cmd(build.cmd, pch[0]) if pch else list(build.cmd)
        rc, output = run([*exec_cmd, "-MD", "-MF", depfile])
        if rc != 0:
            _cas_record("fail")
            return rc, output, "fail"
        kind = "bypass"
        try:
            deps = _filter_pch_dep(_scan_deps(build, depfile, run) if key else None, pch)
            if deps and _store(cas, build, key, deps):
                kind = "miss"
        except _CAS_ERRORS:
            kind = "bypass"
        _cas_record(kind)
        if kind == "miss" and miss_reason and miss_reason[0]:
            _cas_miss_reason(miss_reason[0], miss_reason[1])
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


_ETXTBSY_MAX_ATTEMPTS = 5
_ETXTBSY_BACKOFF_BASE_S = 0.02


def _run_built_exe(exe_path: Path, args: Sequence[str], *, capture: bool) -> str:
    cmd = [str(exe_path), *args]
    for attempt in range(_ETXTBSY_MAX_ATTEMPTS):
        try:
            if capture:
                proc = run_capture(cmd, check=True, merge_stderr=False, prefix="zan_cpp_out_")
                return proc.stdout
            subprocess.run(cmd, check=True)
            return ""
        except OSError as exc:
            if exc.errno != errno.ETXTBSY or attempt + 1 >= _ETXTBSY_MAX_ATTEMPTS:
                raise
            time.sleep(_ETXTBSY_BACKOFF_BASE_S * (attempt + 1))
    raise AssertionError("unreachable")


def _has_define(defines: Sequence[str], extra_flags: Sequence[str], macro: str) -> bool:
    if any(d == macro or d.startswith(f"{macro}=") for d in defines):
        return True
    for i, flag in enumerate(extra_flags):
        if flag == f"-D{macro}" or flag.startswith(f"-D{macro}="):
            return True
        if flag == "-D" and i + 1 < len(extra_flags):
            nxt = extra_flags[i + 1]
            if nxt == macro or nxt.startswith(f"{macro}="):
                return True
    return False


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
    nominmax: bool = True,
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
        if sys.platform == "win32" and nominmax and not _has_define(defines, extra_flags, "NOMINMAX"):
            cmd.append("-DNOMINMAX")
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
        return _run_built_exe(exe_path, args, capture=capture_output)

    if tmp_dir is not None:
        return _run_in(Path(tmp_dir))
    with tempfile.TemporaryDirectory(prefix=prefix or f"zan_{name}_") as td:
        return _run_in(Path(td))


def _cas_compile_cli(argv: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(description="Compile one translation unit through ZAN_CPP_CAS_DIR.")
    parser.add_argument("-o", "--out", required=True)
    parser.add_argument("--work")
    parser.add_argument("cmd", nargs=argparse.REMAINDER)
    args = parser.parse_args(argv)
    cmd = list(args.cmd)
    if cmd and cmd[0] == "--":
        cmd = cmd[1:]
    if not cmd:
        parser.error("missing compiler command after --")
    if "-c" not in cmd:
        parser.error("compiler command must compile a single object (-c)")
    out_flags = [cmd[i + 1] for i, arg in enumerate(cmd[:-1]) if arg == "-o"]
    if out_flags != [args.out] or cmd[-1] == "-o":
        parser.error("compiler command must pass a single -o matching --out")
    rc, _, _ = cas_build(cmd, args.out, work=args.work)
    return rc


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--cas-compile":
        raise SystemExit(_cas_compile_cli(sys.argv[2:]))
    if len(sys.argv) in (2, 3) and sys.argv[1] == "--toolchain-id":
        print(toolchain_id(sys.argv[2] if len(sys.argv) == 3 else cxx_compiler()))
        raise SystemExit(0)
    raise SystemExit("usage: cpp_host_harness.py --cas-compile -o OUT [--work DIR] -- CMD... | --toolchain-id [COMPILER]")
