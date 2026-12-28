"""Compile the sidebar resize grip (production source) against a mock Views host and run it."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

from cpp_host_harness import cas_check_call, cxx_command, exe_name

ROOT = Path(__file__).resolve().parents[2]
ZAN = ROOT / "engine/overlay/chrome/browser/ui/zan"
MOCK = "sidebar_resize_grip_mock.h"


if __name__ == "__main__":
    template = Path(__file__).with_suffix(".cc.in").read_text(encoding="utf-8")
    mock, test = template.split("// TEST\n")
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / MOCK).write_text(mock, encoding="utf-8")
        # Every Chromium header the production files name resolves to the mock host.
        for name in ("zan_sidebar_resize_grip.h", "zan_sidebar_resize_grip.cc"):
            for header in re.findall(r'^#include "([^"]+)"', (ZAN / name).read_text(encoding="utf-8"), re.M):
                if header.startswith("chrome/browser/ui/zan/"):
                    continue
                shim = work / header
                shim.parent.mkdir(parents=True, exist_ok=True)
                shim.write_text(f'#include "{MOCK}"\n', encoding="utf-8")
        src = work / "sidebar_resize_grip_test.cc"
        exe = work / exe_name("sidebar_resize_grip_test")
        src.write_text(f'#include "{MOCK}"\n' + test, encoding="utf-8")
        cas_check_call([*cxx_command(os.environ.get("CXX", "c++")), "-std=c++20", "-I" + str(work),
                        "-I" + str(ROOT / "engine/overlay"), str(src), "-o", str(exe)], exe, work=work)
        subprocess.run([str(exe)], check=True)
