"""Select the macOS browser-test ABI and stage each candidate in its own bundle."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

# The last pinned 0.5.3 engine predates the remote API. Drop with the AppKit fixture.
LOCAL_PIN = "a8ba3cba20c5ccdc6aa45d55867239086ca11ee8d05ae574da564d4937c9ce6d"
LOCAL = "libzan_invar_shell.dylib"
REMOTE = "libzan_remote.dylib"
GPU = "libzan_invar_gpu.dylib"


def libraries():
    manifest = json.loads(Path("engine-manifest.json").read_text())
    return (LOCAL,) if manifest["artifacts"]["darwin-arm64"]["sha256"] == LOCAL_PIN else (REMOTE, GPU)


def packaged(exe):
    siblings = exe.parents[1]
    remote = siblings / "Frameworks" / REMOTE
    legacy = siblings / "Resources" / LOCAL
    if legacy.is_file() and not remote.exists() and libraries() == (LOCAL,):
        return legacy
    if legacy.exists() or not (remote.parent / GPU).is_file():
        raise RuntimeError("Expected only the remote and GPU libraries in the macOS bundle")
    return remote


def copy_app(src, dst):
    # APFS clonefile (cp -cR) avoids byte-copying the full Chromium.app across all 5 macOS suites
    # while keeping each suite's bundle isolated; fall back cleanly on cross-volume or non-APFS copies.
    if sys.platform == "darwin":
        try:
            res = subprocess.run(["cp", "-cR", str(src), str(dst)], capture_output=True)
        except OSError:
            res = None
        if res is not None and res.returncode == 0:
            return
        if dst.is_symlink() or dst.is_file():
            dst.unlink()
        elif dst.exists():
            shutil.rmtree(dst)
    shutil.copytree(src, dst, symlinks=True)


def install_libraries(copy, lib):
    frameworks = copy / "Contents/Frameworks"
    copy_root = copy.resolve()
    for src in (lib, lib.with_name(GPU)):
        dst = frameworks / src.name
        if dst.is_symlink() or not dst.resolve().is_relative_to(copy_root):
            raise RuntimeError("Invalid candidate destination")
        # Replace via a sibling temp file so macOS code-signature/vnode caches
        # never observe an executed Mach-O inode being overwritten in place.
        fd, tmp_name = tempfile.mkstemp(prefix=f".{src.name}.", dir=frameworks)
        os.close(fd)
        tmp_path = Path(tmp_name)
        try:
            shutil.copy2(src, tmp_path)
            os.replace(tmp_path, dst)
        except BaseException:
            tmp_path.unlink(missing_ok=True)
            raise


def swap_libraries(browser_exe, lib):
    if sys.platform != "darwin" or lib is None:
        return lib
    if lib.name == LOCAL and libraries() == (LOCAL,):
        return lib
    if lib.name != REMOTE:
        raise RuntimeError("Expected a remote macOS UI candidate")
    app = browser_exe.parents[2]
    resolved_app = app.resolve()
    if (app.suffix != ".app" or browser_exe.parent != app / "Contents/MacOS"
            or ".engine" in resolved_app.parts or not app.parent.name.startswith("zan-engine-")):
        raise RuntimeError("Expected a staged macOS browser bundle")
    stage_root = os.environ.get("ZAN_ENGINE_STAGE_ROOT")
    if stage_root and not resolved_app.is_relative_to(Path(stage_root).resolve()):
        raise RuntimeError("Expected staged macOS browser bundle inside ZAN_ENGINE_STAGE_ROOT")
    install_libraries(app, lib)
    packaged(browser_exe)
    return None


@contextmanager
def candidate(exe, lib):
    if sys.platform != "darwin" or lib is None:
        yield exe, lib
        return
    if lib.name == LOCAL and libraries() == (LOCAL,):
        yield exe, lib
        return
    if lib.name != REMOTE:
        raise RuntimeError("Expected a remote macOS UI candidate")
    # Neither override a library in the cached engine nor forward a GPU path switch.
    app = exe.parents[2]
    if app.suffix != ".app" or exe.parent != app / "Contents/MacOS":
        raise RuntimeError("Expected a macOS browser bundle")
    stage_root = os.environ.get("ZAN_ENGINE_STAGE_ROOT")
    if stage_root:
        Path(stage_root).mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="zan-engine-", dir=stage_root or None) as tmp:
        copy = Path(tmp) / app.name
        copy_app(app, copy)
        install_libraries(copy, lib)
        browser = copy / exe.relative_to(app)
        packaged(browser)
        yield browser, None


if __name__ == "__main__":
    if sys.argv[1:] == ["--stage"]:
        for trace in (False, True):
            root = Path("ui/out")
            dest = root / ("trace-mac" if trace else "browser-mac")
            dest.mkdir(exist_ok=False)
            for name in libraries():
                src = root / "trace" if trace and name != GPU else root
                shutil.copy2(src / name, dest / name)
    print(libraries()[0])
