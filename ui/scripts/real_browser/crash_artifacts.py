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


CRASHPAD_INFO_STREAM = 0x43500001
ANNOTATION_KEYS = (
    "ptype",
    "prod",
    "ver",
    "DumpWithoutCrashing-file",
    "DumpWithoutCrashing-line",
    "Logging-DUMP_WILL_BE_CHECK_MESSAGE",
    "Logging-FATAL_MILESTONE",
    "LOG_FATAL",  # M159 CHECK(): "file.cc:line: Check failed: ..." then the stack.
    "crash_reason",
    "assertion",
)


def _read_utf8(f, size, rva, limit=512):
    if not rva or rva + 4 > size:
        return ""
    f.seek(rva)
    (length,) = struct.unpack("<I", f.read(4))
    if length > size - (rva + 4):
        return ""
    return f.read(min(length, limit)).decode("utf8", errors="replace").strip()


def _read_crashpad_annotations(f, size, rva, length):
    if length < 52 or rva + length > size:
        return {}
    found = {}

    def take_simple(s_rva, s_len):
        if not s_rva or s_len < 4 or s_rva + s_len > size:
            return
        f.seek(s_rva)
        (n,) = struct.unpack("<I", f.read(4))
        if n > 256 or s_rva + 4 + 8 * n > size:
            return
        for k_rva, v_rva in [struct.unpack("<II", f.read(8)) for _ in range(n)]:
            key = _read_utf8(f, size, k_rva, 128)
            if key in ANNOTATION_KEYS and key not in found:
                found[key] = _read_utf8(f, size, v_rva)

    def take_objects(o_rva, o_len):
        if not o_rva or o_len < 4 or o_rva + o_len > size:
            return
        f.seek(o_rva)
        (n,) = struct.unpack("<I", f.read(4))
        if n > 256 or o_rva + 4 + 12 * n > size:
            return
        for name_rva, kind, _, val_rva in [struct.unpack("<IHHI", f.read(12)) for _ in range(n)]:
            if kind != 1:  # Annotation::Type::kString
                continue
            key = _read_utf8(f, size, name_rva, 128)
            if key in ANNOTATION_KEYS and key not in found:
                found[key] = _read_utf8(f, size, val_rva)

    f.seek(rva + 36)
    sa_len, sa_rva, ml_len, ml_rva = struct.unpack("<4I", f.read(16))
    take_simple(sa_rva, sa_len)
    if ml_rva and ml_len >= 4 and ml_rva + ml_len <= size:
        f.seek(ml_rva)
        (mcount,) = struct.unpack("<I", f.read(4))
        if mcount <= 256 and ml_rva + 4 + 12 * mcount <= size:
            for _, m_len, m_rva in [struct.unpack("<3I", f.read(12)) for _ in range(mcount)]:
                if m_len < 28 or m_rva + m_len > size:
                    continue
                f.seek(m_rva)
                _, _, _, msa_len, msa_rva, ao_len, ao_rva = struct.unpack("<7I", f.read(28))
                take_simple(msa_rva, msa_len)
                take_objects(ao_rva, ao_len)
    return found


def describe(path):
    """Read the standard minidump header, exception stream, and allowlisted Crashpad annotations."""
    size = path.stat().st_size
    report = {"dump": path.name, "bytes": size}
    with path.open("rb") as f:
        try:
            magic, _, count, offset, _, stamp = struct.unpack("<4s5I", f.read(24))
            if magic != b"MDMP" or count > 1024 or offset + 12 * count > size:
                raise ValueError
            report["timestamp"] = stamp
            f.seek(offset)
            streams = [struct.unpack("<3I", f.read(12)) for _ in range(count)]
            for kind, length, rva in streams:
                if kind == 6:  # MINIDUMP_EXCEPTION_STREAM
                    if length < 12 or rva + length > size:
                        raise ValueError
                    f.seek(rva)
                    thread, _, code = struct.unpack("<3I", f.read(12))
                    report.update(thread=thread, exception=f"0x{code:08x}")
                elif kind == CRASHPAD_INFO_STREAM:
                    annotations = _read_crashpad_annotations(f, size, rva, length)
                    if annotations:
                        report["annotations"] = annotations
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
    for report in reports:
        ann = report.get("annotations") or {}
        # summary.json keeps whole values; the log line shows each value's first line.
        detail = " ".join(f"{k}={ann[k].partition(chr(10))[0].strip()}" for k in ANNOTATION_KEYS if k in ann)
        print(f"  {report['dump']}: exception={report.get('exception', '?')} thread={report.get('thread', '?')}"
              + (f" {detail}" if detail else ""), flush=True)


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
