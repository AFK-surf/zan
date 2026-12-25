"""Select the Windows browser-test ABI and stage remote candidates in an isolated app dir."""
from contextlib import contextmanager
import json
import mmap
import os
from pathlib import Path
import shutil
import sys
import tempfile
import time

LOCAL = "zan_invar_shell.dll"
REMOTE = "zan_remote.dll"
GPU = "zan_invar_gpu.dll"
# First Windows host version built with ADR-012 Phase C Step 1 (default remote + UIA ValuePattern).
REMOTE_DEFAULT_MIN_VERSION = (0, 5, 26)
WIN_REMOTE_DEFAULT_MARKER = b"ZAN_WIN_REMOTE_DEFAULT_V1"


def _parse_version(engine_version):
    head = str(engine_version).split("-", 1)[0]
    return tuple(int(part) for part in head.split("."))


def libraries(manifest_path=Path("engine-manifest.json")):
    manifest = json.loads(Path(manifest_path).read_text(encoding="utf-8"))
    if _parse_version(manifest["engineVersion"]) >= REMOTE_DEFAULT_MIN_VERSION:
        # The candidate first. A default-remote host falls back to LOCAL in its own directory, so a CI candidate
        # carries all three libraries of an installed Zan.
        return (REMOTE, GPU, LOCAL)
    return (LOCAL,)


def host_defaults_remote(exe):
    """Return True iff the Windows Chromium binary contains the Phase C Step 1 default-on marker."""
    exe = Path(exe)
    target = exe.with_name("chrome.dll")
    if not target.is_file():
        target = exe
    if not target.is_file() or target.stat().st_size == 0:
        return False
    with target.open("rb") as fh:
        with mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ) as mm:
            return mm.find(WIN_REMOTE_DEFAULT_MARKER) != -1


def packaged(exe, manifest_path=Path("engine-manifest.json")):
    app_dir = Path(exe).parent
    if libraries(manifest_path) == (LOCAL,):
        legacy = app_dir / LOCAL
        if not legacy.is_file():
            raise RuntimeError(f"Expected {LOCAL} beside {exe}")
        return legacy
    remote = app_dir / REMOTE
    gpu = app_dir / GPU
    if not remote.is_file() or not gpu.is_file():
        raise RuntimeError(f"Expected {REMOTE} and {GPU} beside {exe}")
    return remote


def copy_app_dir(src_dir, dst_dir):
    """Mirror a Windows Chromium application directory using fast hardlinks when possible."""
    src_dir = Path(src_dir)
    dst_dir = Path(dst_dir)
    dst_dir.mkdir(parents=True, exist_ok=True)
    for root, dirs, files in os.walk(src_dir):
        rel = Path(root).relative_to(src_dir)
        out_dir = dst_dir / rel
        out_dir.mkdir(parents=True, exist_ok=True)
        for name in files:
            src_file = Path(root) / name
            dst_file = out_dir / name
            if src_file.is_symlink():
                shutil.copy2(src_file, dst_file, follow_symlinks=False)
                continue
            try:
                os.link(src_file, dst_file)
            except OSError:
                shutil.copy2(src_file, dst_file)


def _replace_with_retry(src, dst, *, timeout_s=5.0, interval_s=0.1):
    deadline = time.monotonic() + timeout_s
    while True:
        try:
            os.replace(src, dst)
            return
        except PermissionError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(interval_s)


def install_libraries(app_dir, lib):
    app_dir = Path(app_dir)
    lib = Path(lib)
    app_root = app_dir.resolve()
    for src in (lib, lib.with_name(GPU), lib.with_name(LOCAL)):
        if not src.is_file():
            raise RuntimeError(f"Missing Windows candidate library: {src}")
        dst = app_dir / src.name
        if dst.is_symlink() or not dst.resolve().is_relative_to(app_root):
            raise RuntimeError("Invalid Windows candidate destination")
        fd, tmp_name = tempfile.mkstemp(prefix=f".{src.name}.", dir=app_dir)
        os.close(fd)
        tmp_path = Path(tmp_name)
        try:
            shutil.copy2(src, tmp_path)
            _replace_with_retry(tmp_path, dst)
        except BaseException:
            tmp_path.unlink(missing_ok=True)
            raise


def swap_libraries(browser_exe, lib):
    if sys.platform != "win32" or lib is None:
        return lib
    if lib.name == LOCAL and libraries() == (LOCAL,):
        return lib
    if lib.name != REMOTE:
        raise RuntimeError("Expected a remote Windows UI candidate")
    app_dir = Path(browser_exe).parent
    resolved_dir = app_dir.resolve()
    if ".engine" in resolved_dir.parts or not resolved_dir.parent.name.startswith("zan-engine-"):
        raise RuntimeError("Expected a staged Windows browser directory")
    stage_root = os.environ.get("ZAN_ENGINE_STAGE_ROOT")
    if stage_root and not resolved_dir.is_relative_to(Path(stage_root).resolve()):
        raise RuntimeError("Expected staged Windows browser directory inside ZAN_ENGINE_STAGE_ROOT")
    install_libraries(app_dir, lib)
    packaged(browser_exe)
    return None


@contextmanager
def candidate(exe, lib, *, explicit_remote=False):
    if sys.platform != "win32" or lib is None:
        yield exe, lib
        return
    if lib.name == LOCAL and libraries() == (LOCAL,):
        yield exe, lib
        return
    if lib.name != REMOTE:
        raise RuntimeError("Expected a remote Windows UI candidate")
    app_dir = Path(exe).parent
    stage_root = os.environ.get("ZAN_ENGINE_STAGE_ROOT")
    if stage_root:
        Path(stage_root).mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="zan-engine-", dir=stage_root or None) as tmp:
        copy = Path(tmp) / app_dir.name
        copy_app_dir(app_dir, copy)
        install_libraries(copy, lib)
        browser = copy / Path(exe).name
        packaged(browser)
        if not explicit_remote and not host_defaults_remote(browser):
            raise RuntimeError(
                f"Staged remote Windows UI libraries require a host with "
                f"{WIN_REMOTE_DEFAULT_MARKER.decode('ascii')} (or explicit --win-remote-mode enable)"
            )
        yield browser, None


if __name__ == "__main__":
    if sys.argv[1:] == ["--stage"]:
        for trace in (False, True):
            root = Path("ui/out")
            dest = root / ("trace-win" if trace else "browser-win")
            if dest.exists():
                shutil.rmtree(dest)
            dest.mkdir(parents=True, exist_ok=False)
            names = libraries()
            for name in names:
                src = root / "trace" if trace and name == names[0] else root
                shutil.copy2(src / name, dest / name)
    print(libraries()[0])
