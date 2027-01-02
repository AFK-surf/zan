"""Run one native UI suite and publish only a verified, complete Pion reach snapshot."""

import argparse
import hashlib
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
SEED_INVENTORY_ENV = "ZAN_REACH_SEED_INVENTORY"
MARK_RAN_ENV = "ZAN_REACH_MARK_RAN"
INVENTORY_TEST = "runtime native host entry inventory"
INVENTORY_SIDECAR_FORMAT = "reach-inventory-v1"
REACH_SNAPSHOT_FORMAT = "reach-snap-v2"


def _is_sha256(value: object) -> bool:
    return isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value) is not None


def _is_nonempty_regular_file(path: Path) -> bool:
    try:
        st = os.lstat(path)
    except OSError:
        return False
    return stat.S_ISREG(st.st_mode) and st.st_size > 0


def _read_nonempty_regular_file(path: Path) -> bytes | None:
    if not _is_nonempty_regular_file(path):
        return None
    flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_BINARY", 0)
    try:
        fd = os.open(path, flags)
    except OSError:
        return None
    try:
        st = os.fstat(fd)
        if not stat.S_ISREG(st.st_mode) or st.st_size <= 0:
            return None
        chunks: list[bytes] = []
        while True:
            block = os.read(fd, 65536)
            if not block:
                break
            chunks.append(block)
        data = b"".join(chunks)
        return data if data else None
    except OSError:
        return None
    finally:
        os.close(fd)


def _write_regular_exclusive(path: Path, data: bytes) -> None:
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_BINARY", 0)
    fd = os.open(path, flags, 0o600)
    try:
        view = memoryview(data)
        written = 0
        while written < len(view):
            written += os.write(fd, view[written:])
    except BaseException:
        os.close(fd)
        try:
            path.unlink()
        except OSError:
            pass
        raise
    os.close(fd)


def _sidecar_paths(directory: Path, package: str) -> tuple[Path, Path]:
    return directory / (package + ".inventory.tsv"), directory / (package + ".inventory.json")


def read_inventory_sidecar(directory: Path, package: str, env_fp: str, test_fp: str) -> bytes | None:
    if not _is_sha256(env_fp) or not _is_sha256(test_fp):
        return None
    tsv_path, meta_path = _sidecar_paths(directory, package)
    meta_bytes = _read_nonempty_regular_file(meta_path)
    if meta_bytes is None:
        return None
    try:
        meta = json.loads(meta_bytes)
    except (ValueError, RecursionError):
        return None
    if (not isinstance(meta, dict)
            or meta.get("format") != INVENTORY_SIDECAR_FORMAT
            or meta.get("package") != package
            or meta.get("env_fp") != env_fp
            or meta.get("test_fp") != test_fp
            or not _is_sha256(meta.get("inventory_sha256"))):
        return None
    tsv_bytes = _read_nonempty_regular_file(tsv_path)
    if tsv_bytes is None:
        return None
    if hashlib.sha256(tsv_bytes).hexdigest() != meta["inventory_sha256"]:
        return None
    return tsv_bytes


def publish_inventory_sidecar(directory: Path, package: str, env_fp: str, test_fp: str, data: bytes) -> None:
    if not data or not _is_sha256(env_fp) or not _is_sha256(test_fp):
        raise ValueError("invalid inventory sidecar payload")
    tsv_path, meta_path = _sidecar_paths(directory, package)
    meta = {
        "format": INVENTORY_SIDECAR_FORMAT,
        "package": package,
        "env_fp": env_fp,
        "test_fp": test_fp,
        "inventory_sha256": hashlib.sha256(data).hexdigest(),
    }
    meta_bytes = (json.dumps(meta, sort_keys=True) + "\n").encode("utf-8")
    with tempfile.TemporaryDirectory(dir=directory) as stage:
        tmp_tsv = Path(stage) / "inventory.tsv"
        tmp_meta = Path(stage) / "inventory.json"
        tmp_tsv.write_bytes(data)
        tmp_meta.write_bytes(meta_bytes)
        tmp_tsv.replace(tsv_path)
        tmp_meta.replace(meta_path)


def clear_inventory_sidecar(directory: Path, package: str) -> None:
    tsv_path, meta_path = _sidecar_paths(directory, package)
    meta_path.unlink(missing_ok=True)
    tsv_path.unlink(missing_ok=True)


def read_snapshot_entry(path: Path, package: str) -> tuple[str, dict[str, str]]:
    """Check the envelope and return (env_fp, {test_name: test_fp})."""
    data = json.loads(path.read_bytes())
    if (data["format"] != REACH_SNAPSHOT_FORMAT or data["hash_mode"] != "noline-v1"
            or data["verified"] is not True):
        raise ValueError("unverified or incompatible reach snapshot")
    entry, = data["packages"]
    if entry["package"] != package or entry["stable_id"] != package:
        raise ValueError("wrong package")
    tests = entry["tests"]
    if (not _is_sha256(entry["env_fp"]) or not _is_sha256(entry["pure_inits_fp"])
            or not isinstance(tests, list) or not tests
            or not all(isinstance(t["name"], str) and t["name"]
                       and _is_sha256(t["fp"]) for t in tests)):
        raise ValueError("invalid fingerprints")
    test_fps = {t["name"]: t["fp"] for t in tests}
    if len(test_fps) != len(tests):
        raise ValueError("duplicate tests")
    return entry["env_fp"], test_fps


def read_snapshot(path: Path, package: str) -> int:
    """Check the envelope. Only pionc decides whether fingerprints and environments match."""
    _, test_fps = read_snapshot_entry(path, package)
    return len(test_fps)


def _run_inventory_rerun(
    pionc: str, package: str, out_path: Path, env: dict[str, str] | None = None
) -> tuple[int, bytes | None]:
    inv_result = run_capture_bytes(
        [pionc, "test", "--json", "--filter", INVENTORY_TEST, "ui/packages/" + package],
        env=env,
        capture_stderr=False,
        prefix="zan_pion_reach_",
        runner=subprocess.run,
    )
    if inv_result.returncode:
        sys.stdout.buffer.write(inv_result.stdout)
        return inv_result.returncode, None
    try:
        inv_report = json.loads(inv_result.stdout)
        if (inv_report["ok"] is not True
                or inv_report["packages"] != [package]
                or type(inv_report["total"]) is not int or inv_report["total"] != 1
                or type(inv_report["passed"]) is not int or inv_report["passed"] != 1
                or type(inv_report["failed"]) is not int or inv_report["failed"] != 0):
            raise ValueError("invalid inventory test result")
        inv_bytes = _read_nonempty_regular_file(out_path)
        if inv_bytes is None:
            raise ValueError(f"missing or empty {INVENTORY_ENV}: {out_path}")
    except (OSError, ValueError, KeyError, TypeError, RecursionError) as error:
        sys.stdout.buffer.write(inv_result.stdout)
        print(f"{package}: refusing reach snapshot ({error})", file=sys.stderr)
        return 1, None
    return 0, inv_bytes


def run(pionc: str, package: str, directory: Path) -> int:
    raw_inv = os.environ.get(INVENTORY_ENV, "")
    inv_path = Path(raw_inv) if (package == "zan_shell" and raw_inv) else None
    seed_inventory = (package == "zan_shell" and os.environ.get(SEED_INVENTORY_ENV, "") == "1")
    if inv_path is not None and os.path.lexists(inv_path):
        print(f"{package}: refusing pre-existing {INVENTORY_ENV}: {inv_path}", file=sys.stderr)
        return 1

    directory.mkdir(parents=True, exist_ok=True)
    baseline = directory / (package + ".json")
    args = [pionc, "test", "--json"]
    affected = True
    base_env_fp: str | None = None
    base_tests: dict[str, str] = {}
    try:
        base_env_fp, base_tests = read_snapshot_entry(baseline, package)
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
            fresh_env_fp, fresh_tests = read_snapshot_entry(fresh, package)
            count = len(fresh_tests)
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

        fresh_inv_fp = fresh_tests.get(INVENTORY_TEST)
        inv_tag = ""
        pending_sidecar: tuple[str, str, bytes] | None = None
        clear_sidecar = False
        if inv_path is not None:
            main_inv_bytes = _read_nonempty_regular_file(inv_path)
            if main_inv_bytes is not None:
                if seed_inventory:
                    if fresh_inv_fp is not None:
                        pending_sidecar = (fresh_env_fp, fresh_inv_fp, main_inv_bytes)
                    else:
                        clear_sidecar = True
            elif os.path.lexists(inv_path):
                print(f"{package}: refusing invalid {INVENTORY_ENV}: {inv_path}", file=sys.stderr)
                return 1
            elif affected and not reason and total < count:
                cached = None
                if (fresh_inv_fp is not None
                        and base_env_fp == fresh_env_fp
                        and base_tests.get(INVENTORY_TEST) == fresh_inv_fp):
                    cached = read_inventory_sidecar(directory, package, fresh_env_fp, fresh_inv_fp)
                if cached is not None:
                    try:
                        _write_regular_exclusive(inv_path, cached)
                    except OSError as error:
                        print(f"{package}: refusing reach snapshot ({error})", file=sys.stderr)
                        return 1
                    inv_tag = ", inventory=cached"
                else:
                    rc, inv_bytes = _run_inventory_rerun(pionc, package, inv_path)
                    if rc or inv_bytes is None:
                        return rc or 1
                    if seed_inventory:
                        if fresh_inv_fp is not None:
                            pending_sidecar = (fresh_env_fp, fresh_inv_fp, inv_bytes)
                        else:
                            clear_sidecar = True
                    inv_tag = ", inventory=rerun"
            else:
                print(f"{package}: refusing reach snapshot (missing {INVENTORY_ENV}: {inv_path})", file=sys.stderr)
                return 1
        elif seed_inventory:
            if fresh_inv_fp is None:
                clear_sidecar = True
                inv_tag = ", inventory=missing"
            elif read_inventory_sidecar(directory, package, fresh_env_fp, fresh_inv_fp) is not None:
                inv_tag = ", inventory=kept"
            else:
                seed_out = Path(stage) / "inventory.tsv"
                seed_env = dict(os.environ)
                seed_env[INVENTORY_ENV] = str(seed_out)
                rc, inv_bytes = _run_inventory_rerun(pionc, package, seed_out, env=seed_env)
                if rc or inv_bytes is None:
                    return rc or 1
                pending_sidecar = (fresh_env_fp, fresh_inv_fp, inv_bytes)
                inv_tag = ", inventory=seeded"

        try:
            if pending_sidecar is not None:
                publish_inventory_sidecar(directory, package, *pending_sidecar)
            elif clear_sidecar:
                clear_inventory_sidecar(directory, package)
        except (OSError, ValueError) as error:
            print(f"{package}: refusing inventory sidecar ({error})", file=sys.stderr)
            return 1

        print(f"{package}: passed {total}/{count}, skipped {count-total}, fallback={reason}{inv_tag}")
        fresh.replace(baseline)
        # The merge queue uploads its snapshot only when a test ran. No other run leaves this mark: main caches the directory.
        ran = directory / (package + ".ran")
        if total and os.environ.get(MARK_RAN_ENV, "") == "1":
            ran.write_text(f"{total}\n", encoding="utf-8")
        else:
            ran.unlink(missing_ok=True)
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
