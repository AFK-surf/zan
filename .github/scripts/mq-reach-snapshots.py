"""Fetch the test reach snapshots the merge queue wrote for this push batch, for main to save as caches.

A merge group may not write Actions caches, so its macOS and Windows UI jobs upload the snapshot of a run that ran
tests as an artifact. On a push to main, scan first-parent commits in before..GITHUB_SHA (newest first, bounded to
MAX_BATCH_COMMITS and stopping at the first REACH_REVS input change) so each OS slot independently picks the newest
green merge_group run of ci.yml in this repository that uploaded its snapshot. Anything missing or unexpected leaves
that snapshot unsaved, never a failure.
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
import time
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
MAX_BATCH_COMMITS = 20
ZERO_SHA = "0" * 40
TOTAL_TIMEOUT = 30.0
REACH_REVS_PATHS = ("ui/deps.env", "ui/packages/shell_ui/pion.lock", "ui/packages/zan_shell/pion.lock")
# RuntimeError: an encrypted entry, and as NotImplementedError an unknown compression method.
ERRORS = (OSError, subprocess.SubprocessError, zipfile.BadZipFile, zipfile.LargeZipFile, zlib.error, EOFError,
          AttributeError, KeyError, TypeError, ValueError, RuntimeError)


def gh(path, command=("gh", "api"), timeout=15, deadline=None):
    """Return the answer, reading no more than MAX_BYTES of it."""
    if deadline is not None:
        left = deadline - time.monotonic()
        if left <= 0:
            raise TimeoutError("reach snapshot lookup deadline exceeded")
        timeout = min(timeout, left)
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


def batch_commits(before, head, repo_dir=ROOT, limit=MAX_BATCH_COMMITS):
    """Return first-parent commits in before..head (newest first), or [head] when before is absent/unreachable."""
    if not re.fullmatch("[0-9a-f]{40}", head or ""):
        return []
    if (not before or before == ZERO_SHA or before == head
            or not re.fullmatch("[0-9a-f]{40}", before)):
        return [head]
    try:
        out = subprocess.check_output(
            ["git", "-C", str(repo_dir), "rev-list", "--first-parent",
             f"--max-count={limit}", f"{before}..{head}"],
            stderr=subprocess.DEVNULL, text=True, timeout=15,
        )
    except (OSError, subprocess.SubprocessError):
        return [head]
    commits = [line.strip() for line in out.splitlines() if re.fullmatch("[0-9a-f]{40}", line.strip())]
    if not commits:
        return [head]
    # Stop before any commit whose REACH_REVS inputs differ from head so an older snapshot is never saved under a new key.
    compatible = []
    for cand in commits:
        if cand == head:
            compatible.append(cand)
            continue
        try:
            rc = subprocess.call(
                ["git", "-C", str(repo_dir), "diff", "--quiet", cand, head, "--", *REACH_REVS_PATHS],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15,
            )
        except (OSError, subprocess.SubprocessError):
            break
        if rc != 0:
            break
        compatible.append(cand)
    return compatible or [head]


def collect(api, repo, sha, revs, cache, *, candidates=None):
    """Return {slot: (key, prune prefix)} of the snapshots now under cache/zan-reach-<slot>.

    When `candidates` contains multiple commits from a merged batch (newest first), each OS slot
    independently picks the newest commit whose green merge_group run uploaded that slot's snapshot.
    """
    commits = list(candidates) if candidates is not None else [sha]
    if not commits:
        print(f"No candidate commits for {sha}")
        return {}
    found = {}
    remaining = list(SLOTS)
    for cand in commits:
        if not remaining:
            break
        try:
            run = find_run(api, repo, cand)
            if run is None:
                print(f"No green merge queue run of {cand}")
                continue
            listed = json.loads(api(f"repos/{repo}/actions/runs/{run}/artifacts?per_page=100"))["artifacts"]
        except ERRORS as error:
            print(f"::warning title=Merge queue reach snapshot::lookup stopped early: {error}")
            break
        for slot in list(remaining):
            pattern = re.compile(f"zan-reach-{slot}-([A-Za-z0-9._-]{{8,120}})")
            rows = [(m[1], a) for a in listed if (m := pattern.fullmatch(a["name"])) and not a["expired"]]
            if not rows:
                print(f"{slot}: 0 snapshots in merge queue run {run} ({cand[:7]})")
                continue
            remaining.remove(slot)
            if len(rows) != 1:
                print(f"{slot}: {len(rows)} snapshots in merge queue run {run} ({cand[:7]})")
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
            found[slot] = (prefix + f"{revs}-{cand}", prefix)
            print(f"{slot}: {found[slot][0]} from merge queue run {run}")
    return found


def main():
    if (os.environ["GITHUB_REF"], os.environ["GITHUB_EVENT_NAME"]) != ("refs/heads/main", "push"):
        print("Not a push to main: nothing to save")
        return
    sha, revs = os.environ["GITHUB_SHA"], os.environ["REACH_REVS"]
    before = os.environ.get("BEFORE_SHA") or os.environ.get("GITHUB_EVENT_BEFORE") or ""
    try:
        if not re.fullmatch("[0-9a-f]{40}", sha) or not re.fullmatch("[0-9a-f]+-[0-9a-f]+-[0-9a-f]{64}", revs):
            raise ValueError("unexpected commit or revisions")
        candidates = batch_commits(before, sha)
        deadline = time.monotonic() + TOTAL_TIMEOUT
        found = collect(lambda path: gh(path, deadline=deadline), os.environ["GITHUB_REPOSITORY"], sha, revs,
                        Path(".cache"), candidates=candidates)
    except ERRORS as error:
        print(f"::warning title=Merge queue reach snapshot::lookup failed: {error}")
        return
    if not found:
        return
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as out:
        for slot, (key, _) in found.items():
            print(f"{slot}_key={key}", file=out)
        print("prefixes=" + " ".join(prefix for _, prefix in found.values()), file=out)


if __name__ == "__main__":
    main()
