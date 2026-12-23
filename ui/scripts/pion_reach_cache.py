"""Run one native UI suite and publish only a verified, complete Pion reach snapshot."""

import argparse
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile

_SCRIPT_DIR = str(Path(__file__).resolve().parent)
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)
from cpp_host_harness import run_capture_bytes

INVENTORY_ENV = "ZAN_RUNTIME_INVENTORY_OUT"
INVENTORY_TEST = "runtime native host entry inventory"


def _is_nonempty_regular_file(path: Path) -> bool:
    try:
        st = os.lstat(path)
    except OSError:
        return False
    return stat.S_ISREG(st.st_mode) and st.st_size > 0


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
    raw_inv = os.environ.get(INVENTORY_ENV, "")
    inv_path = Path(raw_inv) if (package == "zan_shell" and raw_inv) else None
    if inv_path is not None and os.path.lexists(inv_path):
        print(f"{package}: refusing pre-existing {INVENTORY_ENV}: {inv_path}", file=sys.stderr)
        return 1

    directory.mkdir(parents=True, exist_ok=True)
    baseline = directory / (package + ".json")
    args = [pionc, "test", "--json"]
    affected = True
    try:
        read_snapshot(baseline, package)
    except (OSError, ValueError, KeyError, TypeError, RecursionError) as error:
        print(f"{package}: full suite ({error})", file=sys.stderr)
        affected = False
    else:
        args.extend(["--affected-from", str(baseline)])

    with tempfile.TemporaryDirectory(dir=directory) as stage:
        fresh = Path(stage) / "reach.json"
        result = run_capture_bytes(
            [*args, "--write-reach", str(fresh), "ui/packages/" + package],
            capture_stderr=False,
            prefix="zan_pion_reach_",
            runner=subprocess.run,
        )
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

        inv_rerun = False
        if inv_path is not None:
            if _is_nonempty_regular_file(inv_path):
                pass
            elif os.path.lexists(inv_path):
                print(f"{package}: refusing invalid {INVENTORY_ENV}: {inv_path}", file=sys.stderr)
                return 1
            elif affected and not reason and total < count:
                inv_result = run_capture_bytes(
                    [pionc, "test", "--json", "--filter", INVENTORY_TEST, "ui/packages/" + package],
                    capture_stderr=False,
                    prefix="zan_pion_reach_",
                    runner=subprocess.run,
                )
                if inv_result.returncode:
                    sys.stdout.buffer.write(inv_result.stdout)
                    return inv_result.returncode
                try:
                    inv_report = json.loads(inv_result.stdout)
                    if (inv_report["ok"] is not True
                            or inv_report["packages"] != [package]
                            or type(inv_report["total"]) is not int or inv_report["total"] != 1
                            or type(inv_report["passed"]) is not int or inv_report["passed"] != 1
                            or type(inv_report["failed"]) is not int or inv_report["failed"] != 0):
                        raise ValueError("invalid inventory test result")
                    if not _is_nonempty_regular_file(inv_path):
                        raise ValueError(f"missing or empty {INVENTORY_ENV}: {inv_path}")
                except (OSError, ValueError, KeyError, TypeError, RecursionError) as error:
                    sys.stdout.buffer.write(inv_result.stdout)
                    print(f"{package}: refusing reach snapshot ({error})", file=sys.stderr)
                    return 1
                inv_rerun = True
            else:
                print(f"{package}: refusing reach snapshot (missing {INVENTORY_ENV}: {inv_path})", file=sys.stderr)
                return 1

        extra = ", inventory=rerun" if inv_rerun else ""
        print(f"{package}: passed {total}/{count}, skipped {count-total}, fallback={reason}{extra}")
        fresh.replace(baseline)
    return 0


def _configure_utf8_streams() -> None:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")


if __name__ == "__main__":
    _configure_utf8_streams()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pionc")
    parser.add_argument("package", choices=("shell_ui", "zan_shell"))
    args = parser.parse_args()
    raise SystemExit(run(args.pionc, args.package, Path(os.environ["ZAN_REACH_DIR"])))
