"""Overlap the installer's two retry waits with the remaining offline fixtures."""
import subprocess
import sys
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def test_ids(suite):
    for test in suite:
        if isinstance(test, unittest.TestSuite):
            yield from test_ids(test)
        else:
            yield test.id()


def main():
    scripts = Path(__file__).resolve().parents[2] / ".github" / "scripts"
    loader = unittest.TestLoader()
    suite = loader.discover(str(scripts), pattern="test_fetch_prebuilt_pion.py")
    cases = list(test_ids(suite))
    if loader.errors or not cases:
        sys.exit("Installer test discovery failed: " + "\n".join(loader.errors))

    # Each test owns its temporary package and install directory. Start the
    # network-retry fixtures first so their real delays elapse concurrently.
    groups = []
    remaining = []
    for case in cases:
        if ".test_transient_" in case:
            groups.append([case])
        else:
            remaining.append(case)
    if remaining:
        groups.append(remaining)

    def run(group):
        return subprocess.run(
            [sys.executable, "-B", "-m", "unittest", "-v", *group],
            cwd=scripts, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )

    failed = False
    with ThreadPoolExecutor(max_workers=3) as pool:
        for result in pool.map(run, groups):
            print(result.stdout, end="")
            failed |= result.returncode != 0
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
