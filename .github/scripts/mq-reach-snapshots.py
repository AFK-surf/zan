"""Fetch the test reach snapshots the merge queue wrote for this exact commit, for main to save as caches.

A merge group may not write Actions caches, so its macOS and Windows UI jobs upload the snapshot of a run that ran
tests as an artifact. The queue lands the very commit it tested: only a green merge_group run of ci.yml in this
repository, for GITHUB_SHA itself, is read. Anything missing or unexpected leaves that snapshot unsaved, never a failure.
"""
import hashlib
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import threading
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "ui/scripts"))
from pion_reach_cache import read_snapshot

WORKFLOW = ".github/workflows/ci.yml"
SLOTS = ("macos", "win")
PACKAGES = ("shell_ui", "zan_shell")
REQUIRED = {p + ".json" for p in PACKAGES}
OPTIONAL = {"zan_shell.inventory.json", "zan_shell.inventory.tsv"}
MAX_BYTES = 8 << 20
# RuntimeError: an encrypted entry, and as NotImplementedError an unknown compression method.
ERRORS = (OSError, subprocess.SubprocessError, zipfile.BadZipFile, zipfile.LargeZipFile, zlib.error, EOFError,
          AttributeError, KeyError, TypeError, ValueError, RuntimeError)


def gh(path, command=("gh", "api"), timeout=15):
    """Return the answer, reading no more than MAX_BYTES of it."""
    with subprocess.Popen([*command, path], stdout=subprocess.PIPE) as process:
        timer = threading.Timer(timeout, process.kill)
        timer.start()
        try:
            data = process.stdout.read(MAX_BYTES + 1)
            if len(data) > MAX_BYTES:
                raise ValueError(f"{path} answers more than {MAX_BYTES} bytes")
            if process.wait():
                raise subprocess.CalledProcessError(process.returncode, path)
            return data
        finally:
            timer.cancel()
            process.kill()  # no effect once it has been waited for


def find_run(api, repo, sha):
    for run in json.loads(api(f"repos/{repo}/actions/workflows/ci.yml/runs?event=merge_group&head_sha={sha}"))["workflow_runs"]:
        if (run["event"] == "merge_group" and run["status"] == "completed" and run["conclusion"] == "success"
                and run["head_sha"] == sha and run["path"].split("@")[0] == WORKFLOW
                and run["repository"]["full_name"] == repo and run["head_repository"]["full_name"] == repo
                and run["head_branch"].startswith("gh-readonly-queue/main/")):
            return run["id"]
    return None


def unpack(data, digest, directory):
    """Check the archive against its digest and its files against what a UI job writes, then write them."""
    if len(data) > MAX_BYTES or digest != "sha256:" + hashlib.sha256(data).hexdigest():
        raise ValueError("archive differs from its digest")
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        infos = {i.filename: i for i in archive.infolist() if i.filename in REQUIRED | OPTIONAL}
        if not REQUIRED <= infos.keys() or sum(i.file_size for i in infos.values()) > MAX_BYTES:
            raise ValueError(f"unexpected files {sorted(archive.namelist())}")
        directory.mkdir(parents=True)
        for name, info in infos.items():
            (directory / name).write_bytes(archive.read(info))
    for package in PACKAGES:
        read_snapshot(directory / (package + ".json"), package)


def collect(api, repo, sha, revs, cache):
    """Return {slot: (key, prune prefix)} of the snapshots now under cache/zan-reach-<slot>."""
    run = find_run(api, repo, sha)
    if run is None:
        print(f"No green merge queue run of {sha}")
        return {}
    listed = json.loads(api(f"repos/{repo}/actions/runs/{run}/artifacts?per_page=100"))["artifacts"]
    found = {}
    for slot in SLOTS:
        pattern = re.compile(f"zan-reach-{slot}-([A-Za-z0-9._-]{{8,120}})")
        rows = [(m[1], a) for a in listed if (m := pattern.fullmatch(a["name"])) and not a["expired"]]
        if len(rows) != 1:
            print(f"{slot}: {len(rows)} snapshots in merge queue run {run}")
            continue
        toolchain, artifact = rows[0]
        try:
            if (artifact.get("size_in_bytes") or 0) > MAX_BYTES:
                raise ValueError(f"{artifact['size_in_bytes']} bytes")
            unpack(api(f"repos/{repo}/actions/artifacts/{int(artifact['id'])}/zip"), artifact["digest"],
                   cache / ("zan-reach-" + slot))
        except ERRORS as error:
            print(f"::warning title=Merge queue reach snapshot::{slot} not saved: {error}")
            continue
        prefix = f"zan-{slot}-reach-v1-{toolchain}-"
        found[slot] = (prefix + f"{revs}-{sha}", prefix)
        print(f"{slot}: {found[slot][0]} from merge queue run {run}")
    return found


def main():
    if (os.environ["GITHUB_REF"], os.environ["GITHUB_EVENT_NAME"]) != ("refs/heads/main", "push"):
        print("Not a push to main: nothing to save")
        return
    sha, revs = os.environ["GITHUB_SHA"], os.environ["REACH_REVS"]
    try:
        if not re.fullmatch("[0-9a-f]{40}", sha) or not re.fullmatch("[0-9a-f]+-[0-9a-f]+-[0-9a-f]{64}", revs):
            raise ValueError("unexpected commit or revisions")
        found = collect(gh, os.environ["GITHUB_REPOSITORY"], sha, revs, Path(".cache"))
    except ERRORS as error:
        print(f"::warning title=Merge queue reach snapshot::lookup failed: {error}")
        return
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as out:
        for slot, (key, _) in found.items():
            print(f"{slot}_key={key}", file=out)
        print("prefixes=" + " ".join(prefix for _, prefix in found.values()), file=out)


if __name__ == "__main__":
    main()
