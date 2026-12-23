"""Bind browser checks and publishing to one artifact on one workflow attempt."""
from concurrent.futures import ThreadPoolExecutor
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


def expected_libraries(platform):
    return (mac_candidate.libraries() if platform == "darwin-arm64"
            else {"win32-x64": ("zan_invar_shell.dll",)}[platform])


def verify_library_dir(dest, platform, *, trace=False):
    expected = expected_libraries(platform)
    root = Path(dest)
    require(root.is_dir(), f"Missing CI library directory: {root}")
    entries = list(root.iterdir())
    names = [p.name for p in entries if not p.is_symlink() and p.is_file()]
    require(len(entries) == len(names) and set(names) == set(expected),
            f"Wrong CI library set for {platform}: {sorted(p.name for p in entries)}")
    for name in expected:
        marked = b"ZAN_TEST_ACTION_TRACE_FILE" in (root / name).read_bytes()
        require(marked == (trace and name == expected[0]), "Wrong trace marker")


def download(row, dest, platform=None, *, trace=False, log=None):
    t_total = time.monotonic()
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
                        file=log if log is not None else sys.stderr,
                        flush=True,
                    )
                    time.sleep(delay)
                else:
                    print(
                        f"artifact {row['id']} download attempt {attempt}/{max_attempts} failed "
                        f"(exit {exc.returncode}){detail}",
                        file=log if log is not None else sys.stderr,
                        flush=True,
                    )
                    raise
        t_api = time.monotonic()
        verify_kwargs = {"stdout": log, "stderr": subprocess.STDOUT} if log is not None else {}
        subprocess.run([bash, ".github/scripts/verify-reuse-run-sha.sh", "--verify-zip-digest",
                        row["name"], str(row["id"]), row["digest"], archive.as_posix()], check=True, **verify_kwargs)
        t_digest = time.monotonic()
        with zipfile.ZipFile(archive) as z:
            names = z.namelist()
            require(names and len(set(names)) == len(names) and all(
                re.fullmatch(r"[\w.+-]+", n) and ".." not in n and n != "." for n in names),
                f"Unexpected artifact paths {names}")
            if platform:
                expected = expected_libraries(platform)
                require(set(names) == set(expected), f"Wrong CI library set for {platform}: {names}")
                for name in expected:
                    marked = b"ZAN_TEST_ACTION_TRACE_FILE" in z.read(name)
                    require(marked == (trace and name == expected[0]), "Wrong trace marker")
            z.extractall(dest)
        t_zip = time.monotonic()
    print(
        f"[timing] download {row['name']} api={(t_api - t_total) * 1000:.0f}ms "
        f"digest={(t_digest - t_api) * 1000:.0f}ms zip={(t_zip - t_digest) * 1000:.0f}ms "
        f"total={(t_zip - t_total) * 1000:.0f}ms",
        file=log if log is not None else sys.stdout,
        flush=True,
    )


PIP_INSTALL_ARGS = (
    "-m", "pip", "install", "--disable-pip-version-check",
    "--no-compile", "--no-warn-script-location",
)
PIP_REQUIREMENTS = "ui/scripts/real_browser/requirements.txt"


def install_requirements(log, *, wheel_dir=None, cache_hit=False, build_wheelhouse=False):
    import shutil

    def run_pip(args):
        return subprocess.run([sys.executable, *args], stdout=log, stderr=subprocess.STDOUT).returncode

    if cache_hit and wheel_dir:
        log.write("pip_mode=wheelhouse-hit\n")
        log.flush()
        rc = run_pip([*PIP_INSTALL_ARGS, "--no-index", "--find-links", str(wheel_dir), "-r", PIP_REQUIREMENTS])
        if rc == 0:
            return 0, False
        log.write(f"pip wheelhouse install failed (exit {rc}); falling back to online pip install\n")
        log.flush()
        rc = run_pip([*PIP_INSTALL_ARGS, "-r", PIP_REQUIREMENTS])
        return rc, False

    if build_wheelhouse and wheel_dir:
        log.write("pip_mode=wheelhouse-build\n")
        log.flush()
        wheel_path = Path(wheel_dir)
        if wheel_path.exists():
            shutil.rmtree(wheel_path)
        wheel_path.mkdir(parents=True, exist_ok=True)
        rc = run_pip(["-m", "pip", "download", "--disable-pip-version-check",
                      "--dest", str(wheel_path), "-r", PIP_REQUIREMENTS])
        if rc == 0 and any(wheel_path.iterdir()):
            rc = run_pip([*PIP_INSTALL_ARGS, "--no-index", "--find-links", str(wheel_path), "-r", PIP_REQUIREMENTS])
            if rc == 0:
                return 0, True
        else:
            rc = rc or 1
        shutil.rmtree(wheel_path, ignore_errors=True)
        return rc, False

    log.write("pip_mode=online\n")
    log.flush()
    return run_pip([*PIP_INSTALL_ARGS, "-r", PIP_REQUIREMENTS]), False


def prefetch(platform, art_id, digest, trace_id="", trace_digest=""):
    t0 = time.monotonic()
    runner_temp = Path(os.environ["RUNNER_TEMP"])
    log_dir = runner_temp / "zan-prep-logs"
    Path("ui/out/trace").mkdir(parents=True, exist_ok=True)
    log_dir.mkdir(parents=True, exist_ok=True)
    wheel_dir = os.environ.get("PIP_WHEEL_DIR") or None
    cache_hit = os.environ.get("PIP_CACHE_HIT") == "true"
    build_wheelhouse = os.environ.get("GITHUB_REF") == "refs/heads/main" and not cache_hit and bool(wheel_dir)
    run, attempt = int(os.environ["GITHUB_RUN_ID"]), int(os.environ["GITHUB_RUN_ATTEMPT"])

    def run_cmd(name, cmd):
        start_ms = (time.monotonic() - t0) * 1000
        log_path = log_dir / f"{name}.log"
        with log_path.open("w", encoding="utf-8", errors="replace") as log:
            rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT).returncode
        end_ms = (time.monotonic() - t0) * 1000
        return name, rc, start_ms, end_ms, log_path, False

    def run_download(name, target_row, dest, *, trace=False, after_ok=None):
        start_ms = (time.monotonic() - t0) * 1000
        log_path = log_dir / f"{name}.log"
        rc = 0
        with log_path.open("w", encoding="utf-8", errors="replace") as log:
            try:
                download(target_row, dest, platform, trace=trace, log=log)
                if after_ok is not None:
                    after_ok()
            except subprocess.CalledProcessError as exc:
                rc = exc.returncode or 1
                log.write(f"{exc}\n")
            except Exception as exc:
                rc = 1
                log.write(f"{exc}\n")
        end_ms = (time.monotonic() - t0) * 1000
        return name, rc, start_ms, end_ms, log_path, False

    def run_pip_task():
        start_ms = (time.monotonic() - t0) * 1000
        log_path = log_dir / "pip.log"
        with log_path.open("w", encoding="utf-8", errors="replace") as log:
            rc, save_wheels = install_requirements(
                log, wheel_dir=wheel_dir, cache_hit=cache_hit, build_wheelhouse=build_wheelhouse,
            )
        end_ms = (time.monotonic() - t0) * 1000
        return "pip", rc, start_ms, end_ms, log_path, save_wheels

    def write_trace_receipt():
        (runner_temp / "zan-verified-trace").write_text(
            f"{trace_id} sha256:{trace_digest}\n", encoding="utf-8",
        )

    records_ms = 0.0

    def run_artifacts_task():
        nonlocal records_ms
        start_ms = (time.monotonic() - t0) * 1000
        t_records = time.monotonic()
        try:
            artifacts = records(f"runs/{run}/artifacts", "artifacts")
            records_ms = (time.monotonic() - t_records) * 1000
            row = artifact(artifacts, run, attempt, platform, False, (art_id, "sha256:" + digest))
            trace_row = (
                artifact(artifacts, run, attempt, platform, False, (trace_id, "sha256:" + trace_digest), trace=True)
                if trace_id else None
            )
        except Exception as exc:
            records_ms = (time.monotonic() - t_records) * 1000
            log_path = log_dir / "artifact.log"
            log_path.write_text(f"{exc}\n", encoding="utf-8")
            end_ms = (time.monotonic() - t0) * 1000
            return [("artifact", 1, start_ms, end_ms, log_path, False)]
        dl_tasks = [lambda: run_download("artifact", row, "ui/out")]
        if trace_row is not None:
            dl_tasks.append(lambda: run_download(
                "trace", trace_row, "ui/out/trace", trace=True, after_ok=write_trace_receipt,
            ))
        with ThreadPoolExecutor(max_workers=len(dl_tasks)) as dl_pool:
            return [future.result() for future in [dl_pool.submit(fn) for fn in dl_tasks]]

    with ThreadPoolExecutor(max_workers=3) as pool:
        art_future = pool.submit(run_artifacts_task)
        pip_future = pool.submit(run_pip_task)
        sync_future = pool.submit(
            run_cmd, "sync", ["node", "engine/scripts/sync-engine.mjs", "--platform", platform, "--no-delta"],
        )
        art_results = art_future.result()
        results = [art_results[0], pip_future.result(), sync_future.result(), *art_results[1:]]

    total_ms = (time.monotonic() - t0) * 1000
    status = 0
    save_pip_wheels = False
    summary = [f"total={total_ms:.0f}ms", f"records_ms={records_ms:.0f}ms"]
    for name, rc, start_ms, end_ms, log_path, save_wheels in results:
        dur_ms = end_ms - start_ms
        summary.append(f"{name}={dur_ms:.0f}ms")
        print(
            f"::group::prefetch {name} (exit {rc}, start=+{start_ms:.0f}ms end=+{end_ms:.0f}ms dur={dur_ms:.0f}ms)",
            flush=True,
        )
        if log_path.exists():
            print(log_path.read_text(encoding="utf-8", errors="replace"), end="", flush=True)
        print("::endgroup::", flush=True)
        if name == "pip" and save_wheels:
            save_pip_wheels = True
        if rc != 0 and status == 0:
            status = rc
    print(f"[timing] prefetch {' '.join(summary)}", flush=True)
    if status != 0:
        sys.exit(status)
    if gh_env := os.environ.get("GITHUB_ENV"):
        with open(gh_env, "a", encoding="utf-8") as stream:
            stream.write("ZAN_PREFETCHED=1\n")
    if save_pip_wheels and (gh_out := os.environ.get("GITHUB_OUTPUT")):
        with open(gh_out, "a", encoding="utf-8") as stream:
            stream.write("save_pip_wheels=1\n")


def seconds(row, field):
    return datetime.fromisoformat(row[field].replace("Z", "+00:00")).timestamp()


def check(jobs, run, attempt, platform, row, release, publish=False, trace=None, *, repeats=1, suites="all"):
    require(isinstance(repeats, int) and not isinstance(repeats, bool) and 1 <= repeats <= 8,
            f"Invalid repeats {repeats!r}")
    require(suites in ("all", "profiles"), f"Invalid suites {suites!r}")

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

    if repeats > 1 or suites != "all":
        require(not release, "Release checks require repeats=1 and suites=all")
        for item in [r for r in jobs if r["name"] == f"Browser {platform} / desktop"]:
            require((item["run_id"], item["run_attempt"]) == (run, attempt)
                    and item.get("conclusion") == "skipped",
                    f"Expected desktop job to be skipped in soak mode, got {item.get('conclusion')!r}")
        item = job("soak")
        start, end = seconds(item, "started_at"), seconds(item, "completed_at")
        verify = step(item, f"Verify artifact {row['id']} {row['digest']}")
        prep = step(item, "Prepare browser")
        profiles_step = step(item, "Run profiles")
        ready, finish = seconds(profiles_step, "started_at"), seconds(profiles_step, "completed_at")
        require(start <= seconds(verify, "started_at") <= seconds(verify, "completed_at")
                <= seconds(prep, "started_at") <= seconds(prep, "completed_at")
                <= ready <= finish <= end, "Invalid soak profiles timings")
        profiles_limit = min(1200, 180 * repeats)
        profiles_total = min(1380, 180 + profiles_limit)
        require(ready - start <= 180, "profiles preparation exceeded 180s")
        require(finish - ready <= profiles_limit, f"profiles exceeded {profiles_limit}s")
        require(finish - start <= profiles_total,
                f"Profiles including preparation exceeded {profiles_total}s")
        probe = step(item, "Run multiselect")
        m_begin, m_done = seconds(probe, "started_at"), seconds(probe, "completed_at")
        require(finish <= m_begin <= m_done <= end, "Invalid multiselect timings")
        sidebar = step(item, "Run sidebar")
        s_begin, s_done = seconds(sidebar, "started_at"), seconds(sidebar, "completed_at")
        require(m_done <= s_begin <= s_done <= end, "Invalid sidebar timings")
        require(s_done - s_begin <= 120, "Sidebar exceeded 120s")
        if suites == "all":
            layout_step = step(item, "Run layout")
            l_begin, l_done = seconds(layout_step, "started_at"), seconds(layout_step, "completed_at")
            layout_limit = min(1200, 120 * repeats)
            require(s_done <= l_begin <= l_done <= end, "Invalid soak layout timings")
            require(l_done - l_begin <= layout_limit, f"layout exceeded {layout_limit}s")
            require(trace and trace["id"] != row["id"], "Missing independent trace artifact")
            require(sum(s["name"].startswith("Verify trace ") for s in item["steps"]) == 1,
                    "Expected one trace download")
            fetch = step(item, f"Verify trace {trace['id']} {trace['digest']}")
            receipt = step(item, "Run trace")
            t_begin, t_done = seconds(receipt, "started_at"), seconds(receipt, "completed_at")
            require(item["steps"].index(layout_step) < item["steps"].index(fetch) < item["steps"].index(receipt)
                    and l_done <= t_begin
                    and seconds(fetch, "started_at") <= seconds(fetch, "completed_at") <= t_begin <= t_done <= end,
                    "Invalid trace order")
            require(t_done - t_begin <= 120, "Trace exceeded 120s")
        else:
            require(all(s["conclusion"] == "skipped" for s in item["steps"]
                        if s["name"] in ("Run layout", "Run trace") or s["name"].startswith("Verify trace ")),
                    "Unexpected layout or trace step on suites=profiles soak")
        wall = end - start
        max_wall = min(1500, 300 + (repeats - 1) * 180)
        print(f"{platform} soak ({suites} x{repeats}): prepare {ready-start:g}s, "
              f"profiles {finish-ready:g}s, wall {wall:g}s")
        require(wall <= max_wall,
                f"{platform} soak job took {wall:g}s including setup and cleanup (limit {max_wall}s)")
        return

    for item in [r for r in jobs if r["name"] == f"Browser {platform} / soak"]:
        require((item["run_id"], item["run_attempt"]) == (run, attempt)
                and item.get("conclusion") == "skipped",
                f"Unexpected soak job run in default mode: {item.get('conclusion')!r}")

    item = job("desktop")
    start, end = seconds(item, "started_at"), seconds(item, "completed_at")
    verify = step(item, f"Verify artifact {row['id']} {row['digest']}")
    uninstall = None
    if release:
        if platform == "win32-x64":
            step(item, "Install candidate Setup")
            if publish:
                step(item, "Verify installed signatures")
            uninstall = step(item, "Uninstall candidate")
        else:
            step(item, "Unpack candidate app")
    prep = step(item, "Prepare browser")
    if not release:
        require(trace and trace["id"] != row["id"], "Missing independent trace artifact")
        require(sum(s["name"].startswith("Verify trace ") for s in item["steps"]) == 1,
                "Expected one trace download")
        fetch = step(item, f"Verify trace {trace['id']} {trace['digest']}")
        suites_step = step(item, "Run browser suites")
        ready, finish = seconds(suites_step, "started_at"), seconds(suites_step, "completed_at")
        require(item["steps"].index(verify) < item["steps"].index(prep)
                < item["steps"].index(fetch) < item["steps"].index(suites_step),
                "Invalid CI step order")
        require(start <= seconds(verify, "started_at") <= seconds(verify, "completed_at")
                <= seconds(prep, "started_at") <= seconds(prep, "completed_at")
                <= ready <= finish <= end, "Invalid browser suites timings")
        require(seconds(fetch, "started_at") <= seconds(fetch, "completed_at") <= ready,
                "Invalid trace timings")
        require(ready - start <= 180, "browser preparation exceeded 180s")
        require(finish - ready <= 300, "browser suites exceeded 300s")
        require(all(s["conclusion"] == "skipped" for s in item["steps"]
                    if s["name"] in ("Run profiles", "Run multiselect", "Run sidebar", "Run layout", "Run trace")),
                "Unexpected split suite step in CI desktop mode")
        wall = end - start
        print(f"{platform} artifact {row['id']} {row['digest']}: "
              f"prepare {ready-start:g}s, suites {finish-ready:g}s, wall {wall:g}s")
        require(wall <= 480,
                f"{platform} browser job took {wall:g}s including setup and cleanup")
        if publish:
            step(job("Wall clock"), "Check both desktops")
        return
    profiles_step = step(item, "Run profiles")
    ready, finish = seconds(profiles_step, "started_at"), seconds(profiles_step, "completed_at")
    require(start <= seconds(verify, "started_at") <= seconds(verify, "completed_at")
            <= seconds(prep, "started_at") <= seconds(prep, "completed_at")
            <= ready <= finish <= end, "Invalid profiles timings")
    require(ready - start <= 180, "profiles preparation exceeded 180s")
    require(finish - ready <= 180, "profiles exceeded 180s")
    profiles_total = 240 if platform == "win32-x64" else 180
    require(finish - start <= profiles_total,
            f"Profiles including preparation exceeded {profiles_total}s")
    require(all(s["conclusion"] == "skipped" for s in item["steps"]
                if s["name"] in ("Run multiselect", "Run browser suites")),
            "Unexpected CI-only step on release")
    sidebar = step(item, "Run sidebar")
    s_begin, s_done = seconds(sidebar, "started_at"), seconds(sidebar, "completed_at")
    require(finish <= s_begin <= s_done <= end, "Invalid sidebar timings")
    print(f"{platform} sidebar: {s_done-s_begin:g}s")
    require(s_done - s_begin <= 120, "Sidebar exceeded 120s")
    layout_step = step(item, "Run layout")
    l_begin, l_done = seconds(layout_step, "started_at"), seconds(layout_step, "completed_at")
    require(s_done <= l_begin <= l_done <= end, "Invalid layout timings")
    require(l_done - l_begin <= 120, "layout exceeded 120s")
    if platform == "win32-x64":
        require(l_done <= seconds(uninstall, "started_at"), "Layout must run before uninstall")
    require(all(s["conclusion"] == "skipped" for s in item["steps"]
                if s["name"] == "Run trace" or s["name"].startswith("Verify trace ")),
            "Unexpected trace on release")
    wall = end - start
    print(f"{platform} artifact {row['id']} {row['digest']}: "
          f"prepare {ready-start:g}s, profiles {finish-ready:g}s, layout {l_done-l_begin:g}s, wall {wall:g}s")
    require(wall <= 480,
            f"{platform} browser job took {wall:g}s including setup and cleanup")
    if publish:
        step(job("Wall clock"), "Check both desktops")


def main(mode, *args):
    if mode == "verify-trace":
        (platform,) = args
        require(not os.environ.get("ZAN_VERSION"), "Trace is CI only")
        verify_library_dir("ui/out/trace", platform, trace=True)
        return
    if mode == "prefetch":
        require(not os.environ.get("ZAN_VERSION"), "Prefetch is CI only")
        prefetch(*args)
        return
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
        raw_repeats = os.environ.get("SOAK_REPEATS", "1") or "1"
        require(re.fullmatch(r"[1-8]", raw_repeats), f"Invalid SOAK_REPEATS {raw_repeats!r}")
        repeats = int(raw_repeats)
        suites = os.environ.get("SOAK_SUITES", "all") or "all"
        require(suites in ("all", "profiles"), f"Invalid SOAK_SUITES {suites!r}")
        trace = None
        if not release and suites == "all":
            expected = os.environ["TRACE_ID"], "sha256:" + os.environ["TRACE_DIGEST"]
            trace = artifact(artifacts, run, attempt, platform, False, expected, trace=True)
        check(jobs, run, attempt, platform, row, release, trace=trace, repeats=repeats, suites=suites)
    else:
        raise ValueError(mode)


if __name__ == "__main__":
    main(*sys.argv[1:])
