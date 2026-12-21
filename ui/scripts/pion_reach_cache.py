"""Run one native UI suite and publish only a verified, complete Pion reach snapshot."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def read_snapshot(path: Path, package: str) -> int:
    """Check the envelope. Only pionc decides whether fingerprints and environments match."""
    data = json.loads(path.read_bytes())
    if (data["format"] != "reach-snap-v1" or data["hash_mode"] != "noline-v1"
            or data["verified"] is not True):
        raise ValueError("unverified or incompatible reach snapshot")
    entry, = data["packages"]
    if entry["package"] != package or entry["stable_id"] != package:
        raise ValueError("wrong package")
    tests = entry["tests"]
    if (not re.fullmatch("[0-9a-f]{64}", entry["env_fp"]) or not isinstance(tests, list)
            or not tests or not all(isinstance(t["name"], str) and t["name"]
                                    and re.fullmatch("[0-9a-f]{64}", t["fp"]) for t in tests)):
        raise ValueError("invalid fingerprints")
    if len({t["name"] for t in tests}) != len(tests):
        raise ValueError("duplicate tests")
    return len(tests)


def run(pionc: str, package: str, directory: Path) -> int:
    directory.mkdir(parents=True, exist_ok=True)
    baseline = directory / (package + ".json")
    args = [pionc, "test", "--json"]
    # Inventory is a side effect of running all zan_shell tests. Never select a subset here.
    affected = not (package == "zan_shell" and os.environ.get("ZAN_RUNTIME_INVENTORY_OUT"))
    if affected:
        try:
            read_snapshot(baseline, package)
        except (OSError, ValueError, KeyError, TypeError, RecursionError) as error:
            print(f"{package}: full suite ({error})", file=sys.stderr)
            affected = False
        else:
            args.extend(["--affected-from", str(baseline)])

    with tempfile.TemporaryDirectory(dir=directory) as stage:
        fresh = Path(stage) / "reach.json"
        result = subprocess.run([*args, "--write-reach", str(fresh), "ui/packages/" + package],
                                stdout=subprocess.PIPE)
        if result.returncode:
            sys.stdout.buffer.write(result.stdout)
            return result.returncode
        try:
            report = json.loads(result.stdout)
            total = report["total"]
            if (report["ok"] is not True or type(report["failed"]) is not int or report["failed"] != 0
                    or report["packages"] != [package] or type(report["passed"]) is not int
                    or type(total) is not int or total < 0 or report["passed"] != total):
                raise ValueError("invalid test result")
            count = read_snapshot(fresh, package)
            reason = None
            if affected:
                selection, = report["selection"]["packages"]
                reason = selection["fallback_reason"]
                if (report["selection"]["mode"] != "affected" or selection["package"] != package
                        or selection["candidates"] != count
                        or selection["selected"] != total or selection["skipped"] != count - total
                        or total > count or (reason and total != count)):
                    raise ValueError("inconsistent selection")
            elif total != count:
                raise ValueError("incomplete full suite")
        except (OSError, ValueError, KeyError, TypeError, RecursionError) as error:
            sys.stdout.buffer.write(result.stdout)
            print(f"{package}: refusing reach snapshot ({error})", file=sys.stderr)
            return 1
        print(f"{package}: passed {total}/{count}, skipped {count-total}, fallback={reason}")
        fresh.replace(baseline)
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pionc")
    parser.add_argument("package", choices=("shell_ui", "zan_shell"))
    args = parser.parse_args()
    raise SystemExit(run(args.pionc, args.package, Path(os.environ["ZAN_REACH_DIR"])))
