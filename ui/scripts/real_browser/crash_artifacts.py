"""Retain only Crashpad minidumps from this Windows CI desktop's synthetic profiles."""
import json
import os
from pathlib import Path
import shutil
import stat
import struct


def ordinary(path, predicate):
    info = path.lstat()
    return (predicate(info.st_mode) and not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            and (not stat.S_ISREG(info.st_mode) or info.st_nlink <= 1))


def describe(path):
    """Read just the standard minidump header and exception stream, never strings or memory."""
    size = path.stat().st_size
    report = {"dump": path.name, "bytes": size}
    with path.open("rb") as f:
        try:
            magic, _, count, offset, _, stamp = struct.unpack("<4s5I", f.read(24))
            if magic != b"MDMP" or count > 1024 or offset + 12 * count > size:
                raise ValueError
            report["timestamp"] = stamp
            f.seek(offset)
            for _ in range(count):
                kind, length, rva = struct.unpack("<3I", f.read(12))
                if kind == 6:  # MINIDUMP_EXCEPTION_STREAM
                    if length < 12 or rva + length > size:
                        raise ValueError
                    f.seek(rva)
                    thread, _, code = struct.unpack("<3I", f.read(12))
                    report.update(thread=thread, exception=f"0x{code:08x}")
                    break
        except (ValueError, struct.error):
            report["status"] = "invalid or incomplete dump"
    return report


def collect(directory, output):
    dest = output / directory.name
    dest.mkdir(parents=True, exist_ok=True)
    reports, errors = [], []
    # Sidebar nests its profile one level down. Never search the runner's
    # other profiles or follow a symlink/junction out of a test directory.
    for profile in (directory, directory / "user-data"):
        if not profile.exists() or not ordinary(profile, stat.S_ISDIR):
            continue
        db = profile / "Crashpad"
        if not db.exists() or not ordinary(db, stat.S_ISDIR):
            continue
        for folder in (db, db / "reports", db / "pending", db / "completed", db / "new"):
            if not folder.exists() or not ordinary(folder, stat.S_ISDIR):
                continue
            for dump in folder.glob("*.dmp"):
                try:
                    if ordinary(dump, stat.S_ISREG):
                        target = dest / f"{len(reports)}-{dump.name}"
                        shutil.copyfile(dump, target)
                        reports.append(describe(target))
                except OSError as error:
                    errors.append({"dump": dump.name, "error": type(error).__name__})
    summary = {"fixture": directory.name, "reports": reports, "errors": errors}
    (dest / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf8")
    print(f"{directory.name}: kept {len(reports)} Crashpad dumps, {len(errors)} errors", flush=True)


if __name__ == "__main__":
    # A step timeout can terminate Python before the context manager unwinds.
    root = Path(os.environ["RUNNER_TEMP"])
    output = root / "zan-crashes"
    output.mkdir(exist_ok=True)
    for fixture in (root / "zan-fixtures").glob("zan-*"):
        # Cleanup may have removed the dumps but left a locked file behind.
        if (output / fixture.name / "summary.json").exists():
            continue
        if ordinary(fixture, stat.S_ISDIR):
            collect(fixture, output)
    (output / "desktop.json").write_text(json.dumps({
        "suite": os.environ["SUITE"], "run": os.environ["GITHUB_RUN_ID"],
        "attempt": os.environ["GITHUB_RUN_ATTEMPT"], "sha": os.environ["GITHUB_SHA"],
        "dumps": len(list(output.glob("*/*.dmp"))),
    }, indent=2), encoding="utf8")
