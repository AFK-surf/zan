"""Compile the page menu's Windows input hooks against a mock Win32 host and run them."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
WIDGET = ROOT / "engine/overlay/chrome/browser/ui/zan/zan_context_menu_widget.cc"


def generate():
    source = WIDGET.read_text()
    start = source.index("#if BUILDFLAG(IS_WIN)\nnamespace {\n") + len("#if BUILDFLAG(IS_WIN)\n")
    hooks = source[start:source.index("#endif  // BUILDFLAG(IS_WIN)", start)]
    return Path(__file__).with_suffix(".cc.in").read_text().replace("/* HOOKS */", hooks)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        src = Path(work) / "context_menu_hooks.cc"
        exe = src.with_suffix("")
        src.write_text(generate())
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        "-I" + str(ROOT / "engine/overlay"), str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
