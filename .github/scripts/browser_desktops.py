"""Bind browser checks and publishing to one artifact on one workflow attempt."""
from datetime import datetime
import json
import os
from pathlib import Path, PureWindowsPath
import re
import subprocess
import sys
import tempfile
import time
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "ui/scripts/real_browser"))
import mac_candidate


def require(ok, message):
    if not ok:
        raise ValueError(message)


def api(path):
    return ["gh", "api", f"repos/{os.environ['GITHUB_REPOSITORY']}/actions/{path}"]


def records(path, key):
    data = json.loads(subprocess.check_output(api(path + "?per_page=100")))
    require(data["total_count"] == len(data[key]), f"Incomplete {key} for {path}")
    return data[key]


def unique(rows, name):
    found = [r for r in rows if r["name"] == name]
    require(len(found) == 1, f"Expected one {name}, got {len(found)}")
    return found[0]


def artifact(rows, run, attempt, platform, release, expected=None, *, trace=False):
    kind = "trace" if trace else "release" if release else "browser"
    row = unique(rows, f"zan-{kind}-{platform}-attempt-{attempt}")
    require(row["workflow_run"]["id"] == run and row["expired"] is False, f"Wrong run or expired {row['name']}")
    identity = str(row["id"]), row["digest"]
    require(re.fullmatch("[1-9][0-9]*", identity[0]) and re.fullmatch("sha256:[a-f0-9]{64}", identity[1]),
            f"Invalid artifact identity {identity}")
    if expected is not None:
        require(identity == expected, f"Expected {expected}, got {identity}")
    return row


DOWNLOAD_RETRY_DELAYS = (2, 5)


def download(row, dest, platform=None, *, trace=False):
    bash = "bash"
    if sys.platform == "win32":
        # A bare bash can resolve to the WSL launcher instead of the runner's Git Bash.
        bash = os.environ.get("ZAN_GIT_BASH", "")
        exe = PureWindowsPath(bash)
        require(exe.is_absolute() and exe.name.lower() == "bash.exe",
                "Expected an absolute Git Bash executable in ZAN_GIT_BASH")
    with tempfile.TemporaryDirectory() as tmp:
        archive = Path(tmp, "candidate.zip")
        cmd = api(f"artifacts/{row['id']}/zip")
        max_attempts = len(DOWNLOAD_RETRY_DELAYS) + 1
        for attempt in range(1, max_attempts + 1):
            try:
                with archive.open("wb") as out:
                    subprocess.run(cmd, stdout=out, stderr=subprocess.PIPE, check=True)
                break
            except subprocess.CalledProcessError as exc:
                err = (exc.stderr.decode("utf-8", errors="replace")
                       if isinstance(exc.stderr, (bytes, bytearray)) else (exc.stderr or "")).strip()
                detail = f": {err}" if err else ""
                if attempt < max_attempts:
                    delay = DOWNLOAD_RETRY_DELAYS[attempt - 1]
                    print(
                        f"artifact {row['id']} download attempt {attempt}/{max_attempts} failed "
                        f"(exit {exc.returncode}){detail}; retrying in {delay}s",
                        file=sys.stderr,
                        flush=True,
                    )
                    time.sleep(delay)
                else:
                    print(
                        f"artifact {row['id']} download attempt {attempt}/{max_attempts} failed "
                        f"(exit {exc.returncode}){detail}",
                        file=sys.stderr,
                        flush=True,
                    )
                    raise
        subprocess.run([bash, ".github/scripts/verify-reuse-run-sha.sh", "--verify-zip-digest",
                        row["name"], str(row["id"]), row["digest"], archive.as_posix()], check=True)
        with zipfile.ZipFile(archive) as z:
            names = z.namelist()
            require(names and len(set(names)) == len(names) and all(
                re.fullmatch(r"[\w.+-]+", n) and ".." not in n and n != "." for n in names),
                f"Unexpected artifact paths {names}")
            if platform:
                expected = (mac_candidate.libraries() if platform == "darwin-arm64"
                            else {"win32-x64": ("zan_invar_shell.dll",)}[platform])
                require(set(names) == set(expected), f"Wrong CI library set for {platform}: {names}")
                for name in expected:
                    marked = b"ZAN_TEST_ACTION_TRACE_FILE" in z.read(name)
                    require(marked == (trace and name == expected[0]), "Wrong trace marker")
            z.extractall(dest)


def seconds(row, field):
    return datetime.fromisoformat(row[field].replace("Z", "+00:00")).timestamp()


def check(jobs, run, attempt, platform, row, release, publish=False, trace=None):
    def job(label):
        item = unique(jobs, f"Browser {platform} / {label}")
        require((item["run_id"], item["run_attempt"]) == (run, attempt)
                and item["status"] == "completed" and item["conclusion"] == "success",
                f"Missing successful {label} in {run}/{attempt}")
        return item

    def step(item, name):
        s = unique(item["steps"], name)
        require(s["conclusion"] == "success", f"{item['name']} {name} was {s['conclusion']}")
        return s

    starts, ends = [], []
    for suite, limit in (("profiles", 180), ("layout", 120)):
        item = job(suite)
        start, end = seconds(item, "started_at"), seconds(item, "completed_at")
        starts.append(start)
        ends.append(end)
        verify = step(item, f"Verify artifact {row['id']} {row['digest']}")
        if release:
            if platform == "win32-x64":
                step(item, "Install candidate Setup")
                if publish:
                    step(item, "Verify installed signatures")
                uninstall = step(item, "Uninstall candidate")
            else:
                step(item, "Unpack candidate app")
        prep = step(item, "Prepare browser")
        cases = step(item, f"Run {suite}")
        ready, finish = seconds(cases, "started_at"), seconds(cases, "completed_at")
        require(start <= seconds(verify, "started_at") <= seconds(verify, "completed_at")
                <= seconds(prep, "started_at") <= seconds(prep, "completed_at")
                <= ready <= finish <= end, f"Invalid {suite} timings")
        if not release and suite == "layout":
            require(trace and trace["id"] != row["id"], "Missing independent trace artifact")
            require(sum(s["name"].startswith("Verify trace ") for s in item["steps"]) == 1,
                    "Expected one trace download")
            fetch = step(item, f"Verify trace {trace['id']} {trace['digest']}")
            receipt = step(item, "Run trace")
            began, last = seconds(receipt, "started_at"), seconds(receipt, "completed_at")
            require(item["steps"].index(cases) < item["steps"].index(fetch) < item["steps"].index(receipt)
                    and finish <= seconds(fetch, "started_at") <= seconds(fetch, "completed_at")
                    <= began <= last <= end, "Invalid trace order")
            require(last - began <= 120, "Trace exceeded 120s")
            print(f"{platform} trace: fetch and wait {began-finish:g}s, tests {last-began:g}s")
        else:
            require(all(s["conclusion"] == "skipped" for s in item["steps"]
                        if s["name"] == "Run trace" or s["name"].startswith("Verify trace ")),
                    "Unexpected trace on profiles or release")
        print(f"{platform} {suite}: queued {start - seconds(item, 'created_at'):g}s, "
              f"prepare {ready-start:g}s, tests {finish-ready:g}s, after suite {end-finish:g}s")
        require(ready - start <= 180, f"{suite} preparation exceeded 180s")
        require(finish - ready <= limit, f"{suite} exceeded {limit}s")
        if suite == "profiles":
            profiles_total = 240 if release and platform == "win32-x64" else 180
            require(finish - start <= profiles_total,
                    f"Profiles including preparation exceeded {profiles_total}s")
        if suite == "profiles" and not release:
            probe = step(item, "Run multiselect")
            begin, done = seconds(probe, "started_at"), seconds(probe, "completed_at")
            require(finish <= begin <= done <= end, "Invalid multiselect timings")
            print(f"{platform} multiselect: {done-begin:g}s")
            finish = done
        else:
            require(all(s["conclusion"] == "skipped" for s in item["steps"] if s["name"] == "Run multiselect"),
                    "Unexpected multiselect run")
        if suite == "profiles":
            sidebar = step(item, "Run sidebar")
            begin, done = seconds(sidebar, "started_at"), seconds(sidebar, "completed_at")
            require(finish <= begin <= done <= end, "Invalid sidebar timings")
            if release and platform == "win32-x64":
                require(done <= seconds(uninstall, "started_at"), "Sidebar must run before uninstall")
            print(f"{platform} sidebar: {done-begin:g}s")
            require(done - begin <= 120, "Sidebar exceeded 120s")
        else:
            require(all(s["conclusion"] == "skipped" for s in item["steps"] if s["name"] == "Run sidebar"),
                    "Unexpected sidebar run on layout desktop")
    span = max(ends) - min(starts)
    max_job_wall = max(end - start for start, end in zip(starts, ends))
    print(f"{platform} artifact {row['id']} {row['digest']}: "
          f"start skew {abs(starts[0]-starts[1]):g}s, max job {max_job_wall:g}s, wall {span:g}s")
    require(max_job_wall <= 300,
            f"{platform} browser job took {max_job_wall:g}s including setup and cleanup")
    if publish:
        step(job("Wall clock"), "Check both desktops")


def main(mode, *args):
    run, attempt = int(os.environ["GITHUB_RUN_ID"]), int(os.environ["GITHUB_RUN_ATTEMPT"])
    if mode == "stage":
        run, attempt = map(int, args)
        source = json.loads(subprocess.check_output(api(f"runs/{run}")))
        require(source["run_attempt"] == attempt, "Obsolete release attempt")
        if run != int(os.environ["GITHUB_RUN_ID"]):
            require(source["status"] == "completed" and source["conclusion"] == "success",
                    "Prior release failed or has not finished")
    artifacts = records(f"runs/{run}/artifacts", "artifacts")
    if mode in ("stage", "check"):
        jobs = records(f"runs/{run}/attempts/{attempt}/jobs", "jobs")
    if mode == "stage":
        for platform, dest in (("darwin-arm64", "stage-mac"), ("win32-x64", "stage-win")):
            row = artifact(artifacts, run, attempt, platform, True)
            check(jobs, run, attempt, platform, row, True, publish=True)
            download(row, dest)
        return
    platform, art_id, digest = args
    release = bool(os.environ["ZAN_VERSION"])
    if mode == "trace":
        require(not release, "Trace is CI only")
        trace = artifact(artifacts, run, attempt, platform, False, (art_id, "sha256:" + digest), trace=True)
        download(trace, "ui/out/trace", platform, trace=True)
        return
    row = artifact(artifacts, run, attempt, platform, release, (art_id, "sha256:" + digest))
    if mode == "download":
        download(row, f"dist/{platform}" if release else "ui/out", None if release else platform)
    elif mode == "check":
        trace = None
        if not release:
            expected = os.environ["TRACE_ID"], "sha256:" + os.environ["TRACE_DIGEST"]
            trace = artifact(artifacts, run, attempt, platform, False, expected, trace=True)
        check(jobs, run, attempt, platform, row, release, trace=trace)
    else:
        raise ValueError(mode)


if __name__ == "__main__":
    main(*sys.argv[1:])
