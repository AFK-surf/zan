#!/usr/bin/env python3
"""Builds and runs zan_invar_bridge_lease_probe.c (zan_invar_bridge.c as it is,
its Pion and Invar calls stubbed; Mock host): the Peek rail lease the bridge
hands Pion at attach and what an attach keeps of an id's last host."""

import os
import platform
import subprocess
import sys
import tempfile
from pathlib import Path

from cpp_host_harness import cas_check_call

ROOT = Path(__file__).resolve().parents[2]


def main() -> int:
    cc = os.environ.get("CC", "clang")
    probe = ROOT / "ui/scripts/zan_invar_bridge_lease_probe.c"
    include = ROOT / "engine/overlay/chrome/browser/ui/zan"
    flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{include}"]
    sys_name = platform.system()
    if sys_name in ("Darwin", "Linux"):
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    if sys_name == "Darwin":
        libs = ["-lobjc"]
    elif sys_name == "Windows":
        libs = ["-luser32", "-lcomctl32", "-limm32"]
    else:
        libs = []
    with tempfile.TemporaryDirectory() as td:
        out = os.path.join(td, "probe.exe" if sys_name == "Windows" else "probe")
        cas_check_call([cc, *flags, str(probe), "-o", out, *libs], out, work=td)
        run = subprocess.run([out], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print(run.stdout, end="")
    if run.returncode != 0 or "ZAN_INVAR_BRIDGE_LEASE_PASS" not in run.stdout:
        return 1
    print("zan_invar_bridge_lease_test: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
