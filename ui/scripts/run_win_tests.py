#!/usr/bin/env python3
"""Auto-discover and run independent Windows C++ (*_test.cc) and Python (*_test.py) UI test harnesses in parallel."""

import concurrent.futures
import glob
import os
import subprocess
import sys

EXTRA_CC_SRCS = {
    "profile_gate_test.cc": ["engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc"],
}


def run_cmds(cmds: list[list[str]]) -> tuple[int, str]:
    chunks: list[str] = []
    for cmd in cmds:
        proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding="utf-8", errors="replace")
        if proc.stdout:
            chunks.append(proc.stdout)
        if proc.returncode != 0:
            return proc.returncode, "".join(chunks)
    return 0, "".join(chunks)


def main() -> int:
    cxx = os.environ["CXX"]
    os.makedirs(os.path.join("ui", "out"), exist_ok=True)
    base_cxx = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Iengine/overlay"]
    cc_tests = sorted(glob.glob(os.path.join("ui", "scripts", "*_test.cc")))
    py_tests = sorted(glob.glob(os.path.join("ui", "scripts", "*_test.py")))

    tasks: list[tuple[str, list[list[str]]]] = []
    for src in cc_tests:
        base = os.path.basename(src)
        name = base[:-3]
        exe = os.path.join("ui", "out", f"{name}.exe")
        srcs = [*EXTRA_CC_SRCS.get(base, []), src]
        tasks.append((name, [[*base_cxx, *srcs, "-o", exe], [exe]]))
    for script in py_tests:
        tasks.append((script.replace("\\", "/"), [[sys.executable, script]]))

    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as executor:
        futures = [(name, executor.submit(run_cmds, cmds)) for name, cmds in tasks]
        results = [(name, fut.result()) for name, fut in futures]

    failed = 0
    for name, (rc, output) in results:
        print(f"=== {name} (rc={rc}) ===", flush=True)
        if output:
            print(output, end="", flush=True)
        if rc != 0:
            failed += 1

    if failed:
        return 1
    print(f"WIN_OFFLINE_TESTS_OK: {len(results)}/{len(results)} passed (auto-discovered)", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
