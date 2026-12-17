#!/usr/bin/env python3
"""Shared stdlib-only harness for C++20 host-extraction tests under ui/scripts/."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from functools import lru_cache
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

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
        subprocess.run(cmd, check=True)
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
