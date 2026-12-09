#!/usr/bin/env python3
"""Run independent Windows C++ and Python UI test harnesses in parallel."""

import concurrent.futures
import os
import subprocess
import sys

PYTHON_TESTS = [
    "ui/scripts/store_sidebar_regression_test.py",
    "ui/scripts/store_io_test.py",
    "ui/scripts/member_rescue_test.py",
    "ui/scripts/delete_lifecycle_test.py",
    "ui/scripts/multiprofile_ux_test.py",
    "ui/scripts/inset_corner_masks_test.py",
    "ui/scripts/compact_header_policy_test.py",
]


def run_cmd(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, capture_output=True, text=True)


def main() -> int:
    cxx = os.environ["CXX"]
    tasks: list[tuple[str, list[str]]] = [
        (
            "profile_gate_test",
            [
                cxx,
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-Iengine/overlay",
                "engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc",
                "ui/scripts/profile_gate_test.cc",
                "-o",
                os.path.join("ui", "out", "profile_gate_test.exe"),
            ],
        ),
        *[(script, [sys.executable, script]) for script in PYTHON_TESTS],
    ]

    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as executor:
        futures = [(name, executor.submit(run_cmd, cmd)) for name, cmd in tasks]
        results = [(name, fut.result()) for name, fut in futures]

    failed = 0
    for name, proc in results:
        print(f"=== {name} (rc={proc.returncode}) ===", flush=True)
        if proc.stdout:
            print(proc.stdout, end="", flush=True)
        if proc.stderr:
            print(proc.stderr, end="", flush=True)
        if proc.returncode != 0:
            failed += 1

    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
