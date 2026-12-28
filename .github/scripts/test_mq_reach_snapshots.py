#!/usr/bin/env python3
"""Offline checks for mq-reach-snapshots.py against a fake Actions API."""
from contextlib import redirect_stdout
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import time
import unittest
from unittest import mock
import zipfile
import zlib

spec = importlib.util.spec_from_file_location("mq_reach_snapshots", Path(__file__).with_name("mq-reach-snapshots.py"))
mq = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mq)

REPO, SHA, REVS = "o/r", "a" * 40, "b" * 40 + "-" + "c" * 40 + "-" + "d" * 64
TC = {"macos": "Apple-clang-version-17.0.0-sdk15.5", "win": "clang-version-19.1.0-msvc14.40-sdk10.0.22621.0"}
RUN = {"id": 7, "event": "merge_group", "status": "completed", "conclusion": "success", "head_sha": SHA,
       "path": ".github/workflows/ci.yml", "head_branch": "gh-readonly-queue/main/pr-1-x",
       "repository": {"full_name": REPO}, "head_repository": {"full_name": REPO}}


def snapshot(package, **over):
    return json.dumps({"format": "reach-snap-v1", "hash_mode": "noline-v1", "verified": True, "packages": [
        {"package": package, "stable_id": package, "env_fp": "e" * 64, "tests": [{"name": "t", "fp": "f" * 64}]}], **over})


def archive(**over):
    files = {"shell_ui.json": snapshot("shell_ui"), "zan_shell.json": snapshot("zan_shell"), "zan_shell.ran": "3\n",
             "zan_shell.inventory.tsv": "x", "zan_shell.inventory.json": "{}"}
    files.update({k.replace("__", "."): v for k, v in over.items()})
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w") as z:
        for name, data in files.items():
            if data is not None:
                z.writestr(name, data)
    return out.getvalue()


class Snapshots(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.cache = Path(tmp.name) / ".cache"

    def collect(self, run=(), rows=None, zips=None, digests=None):
        zips = zips or {"macos": archive(), "win": archive()}
        rows = rows if rows is not None else [
            {"id": i, "name": f"zan-reach-{slot}-{TC[slot]}", "expired": False,
             "digest": (digests or {}).get(slot, "sha256:" + hashlib.sha256(zips[slot]).hexdigest())}
            for i, slot in enumerate(mq.SLOTS)] + [{"id": 9, "name": "zan-trace-darwin-arm64-attempt-1", "expired": False}]
        self.calls = []

        def api(path):
            self.calls.append(path)
            if "/workflows/ci.yml/runs?" in path:
                self.assertIn(f"event=merge_group&head_sha={SHA}", path)
                return json.dumps({"workflow_runs": [{**RUN, **dict(run)}]}).encode()
            if path.endswith("/runs/7/artifacts?per_page=100"):
                return json.dumps({"artifacts": rows}).encode()
            return zips[mq.SLOTS[int(path.split("/")[-2])]]
        self.api = api
        with redirect_stdout(io.StringIO()):
            return mq.collect(api, REPO, SHA, REVS, self.cache)

    def test_saves_both_under_the_restore_keys(self):
        self.assertEqual(self.collect(), {
            slot: (f"zan-{slot}-reach-v1-{TC[slot]}-{REVS}-{SHA}", f"zan-{slot}-reach-v1-{TC[slot]}-") for slot in mq.SLOTS})
        for slot in mq.SLOTS:
            self.assertEqual({p.name for p in (self.cache / f"zan-reach-{slot}").iterdir()}, mq.REQUIRED | mq.OPTIONAL)

    def test_only_a_green_queue_run_of_this_commit(self):
        for over in ({"event": "pull_request"}, {"conclusion": "failure"}, {"status": "in_progress"}, {"head_sha": "0" * 40},
                     {"path": ".github/workflows/other.yml"}, {"head_branch": "main"},
                     {"head_repository": {"full_name": "fork/r"}}, {"repository": {"full_name": "fork/r"}}):
            self.assertEqual(self.collect(run=over.items()), {}, over)
            self.assertEqual(len(self.calls), 1, over)

    def test_one_bad_or_missing_snapshot_leaves_the_other(self):
        for bad in (archive(zan_shell__json=None), archive(shell_ui__json=snapshot("shell_ui", verified=False)),
                    archive(zan_shell__json=snapshot("shell_ui")), archive(zan_shell__json="{"), b"not a zip"):
            self.assertEqual(set(self.collect(zips={"macos": bad, "win": archive()})), {"win"})
            for slot in mq.SLOTS:
                for p in (self.cache / f"zan-reach-{slot}").glob("*"):
                    p.unlink()
                if (self.cache / f"zan-reach-{slot}").exists():
                    (self.cache / f"zan-reach-{slot}").rmdir()
        self.assertEqual(set(self.collect(digests={"win": "sha256:" + "0" * 64})), {"macos"})

    def test_an_unreadable_archive_leaves_the_other_and_never_fails(self):
        read = zipfile.ZipFile.read
        for error in (NotImplementedError("compression"), RuntimeError("encrypted"), zlib.error("bad stream"),
                      zipfile.LargeZipFile("zip64"), EOFError()):
            def fail_once(archive_, info, failed=[]):
                if not failed:
                    failed.append(1)
                    raise error
                return read(archive_, info)
            shutil.rmtree(self.cache, ignore_errors=True)
            with mock.patch.object(zipfile.ZipFile, "read", fail_once):
                self.assertEqual(set(self.collect()), {"win"}, error)
            shutil.rmtree(self.cache, ignore_errors=True)
            self.collect()  # sets self.api
            shutil.rmtree(self.cache)
            fail_once.__defaults__[0].clear()
            cwd = os.getcwd()
            os.chdir(self.cache.parent)
            try:
                with mock.patch.object(zipfile.ZipFile, "read", fail_once):
                    out = self.main(self.api)
            finally:
                os.chdir(cwd)
            self.assertNotIn("macos", out)
            self.assertIn(f"win_key=zan-win-reach-v1-{TC['win']}-{REVS}-{SHA}\n", out)

    def test_an_oversized_artifact_is_not_downloaded(self):
        row = {"id": 0, "name": "zan-reach-macos-" + TC["macos"], "expired": False, "digest": "", "size_in_bytes": mq.MAX_BYTES + 1}
        self.assertEqual(self.collect(rows=[row]), {})
        self.assertEqual(len(self.calls), 2)

    def test_answers_are_read_up_to_the_limit(self):
        def answer(code, **kw):
            return mq.gh("x", command=(sys.executable, "-c", code), **kw)
        self.assertEqual(answer("print('ok')").strip(), b"ok")
        started = time.monotonic()
        with mock.patch.object(mq, "MAX_BYTES", 1000):
            with self.assertRaises(ValueError):
                answer("import sys\nwhile True: sys.stdout.write('x' * 4096)")
        with self.assertRaises(mq.subprocess.CalledProcessError):
            answer("raise SystemExit(1)")
        with self.assertRaises(mq.subprocess.CalledProcessError):
            answer("import time; time.sleep(60)", timeout=0.5)
        self.assertLess(time.monotonic() - started, 30)

    def test_artifact_names(self):
        row = {"id": 0, "name": "zan-reach-macos-" + TC["macos"], "expired": False}
        for rows in ([], [{**row, "expired": True}], [row, {**row, "name": row["name"] + "x"}],
                     [{**row, "name": "zan-reach-macos-a b/../c"}]):
            self.assertEqual(self.collect(rows=rows), {})

    def main(self, api, **env):
        out = self.cache.parent / "out"
        out.write_text("")
        env = {"GITHUB_REF": "refs/heads/main", "GITHUB_EVENT_NAME": "push", "GITHUB_SHA": SHA, "REACH_REVS": REVS,
               "GITHUB_REPOSITORY": REPO, "GITHUB_OUTPUT": str(out), **env}
        with mock.patch.dict(os.environ, env), mock.patch.object(mq, "gh", api), redirect_stdout(io.StringIO()):
            mq.main()
        return out.read_text()

    def test_never_fails_the_job_and_reads_only_on_a_main_push(self):
        def refuse(path):
            raise AssertionError("no lookup expected")
        for env in ({"GITHUB_EVENT_NAME": "merge_group"}, {"GITHUB_EVENT_NAME": "schedule"},
                    {"GITHUB_REF": "refs/pull/1/merge"}, {"REACH_REVS": "--"}):
            self.assertEqual(self.main(refuse, **env), "", env)

        def broken(path):
            raise mq.subprocess.CalledProcessError(1, "gh")
        for api in (broken, lambda path: b"null", lambda path: b"<html>", lambda path: b'{"workflow_runs": null}'):
            self.assertEqual(self.main(api), "")


if __name__ == "__main__":
    unittest.main()
