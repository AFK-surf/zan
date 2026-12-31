"""Bind browser checks and publishing to one artifact on one workflow attempt."""
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path, PureWindowsPath
import re
import shutil
import subprocess
import sys
import sysconfig
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "ui/scripts/real_browser"))
import mac_candidate
import win_candidate


def require(ok, message):
    if not ok:
        raise ValueError(message)


_TOKEN_LOCK = threading.Lock()
_CACHED_GH_TOKEN = None
_CROSS_ORIGIN_STRIP_HEADERS = frozenset({
    "authorization",
    "proxy-authorization",
    "cookie",
    "accept",
    "x-github-api-version",
})


def _github_token():
    global _CACHED_GH_TOKEN
    token = os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN")
    if token:
        return token
    with _TOKEN_LOCK:
        if _CACHED_GH_TOKEN is None:
            _CACHED_GH_TOKEN = subprocess.check_output(
                ["gh", "auth", "token"], text=True, stderr=subprocess.DEVNULL,
            ).strip()
        return _CACHED_GH_TOKEN


def _origin(url):
    parts = urllib.parse.urlsplit(url)
    scheme = parts.scheme.lower()
    host = (parts.hostname or "").lower()
    port = parts.port
    if port is None:
        port = 443 if scheme == "https" else 80 if scheme == "http" else None
    return scheme, host, port


class _StripAuthRedirectHandler(urllib.request.HTTPRedirectHandler):
    """Strip credentials and API headers on cross-origin redirects; refuse HTTPS downgrades."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        target = urllib.parse.urljoin(req.full_url, newurl)
        src_origin = _origin(req.full_url)
        dst_origin = _origin(target)
        if src_origin[0] == "https" and dst_origin[0] != "https":
            raise ValueError(f"Refusing insecure redirect from {req.full_url} to {target}")
        new_req = super().redirect_request(req, fp, code, msg, headers, target)
        if new_req is None:
            return None
        if dst_origin != src_origin:
            new_req.headers = {
                k: v for k, v in new_req.headers.items() if k.lower() not in _CROSS_ORIGIN_STRIP_HEADERS
            }
            new_req.unredirected_hdrs = {
                k: v for k, v in new_req.unredirected_hdrs.items() if k.lower() not in _CROSS_ORIGIN_STRIP_HEADERS
            }
        return new_req


def _api_url(path):
    return f"https://api.github.com/repos/{os.environ['GITHUB_REPOSITORY']}/actions/{path}"


def _open_url(path, *, timeout=30):
    headers = {
        "Accept": "application/vnd.github+json",
        "X-GitHub-Api-Version": "2022-11-28",
        "User-Agent": "zan-ci",
    }
    token = _github_token()
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(_api_url(path), headers=headers)
    opener = urllib.request.build_opener(_StripAuthRedirectHandler())
    return opener.open(req, timeout=timeout)


def api_json(path, *, timeout=30):
    with _open_url(path, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def records(path, key):
    data = api_json(path + "?per_page=100")
    require(data["total_count"] == len(data[key]), f"Incomplete {key} for {path}")
    return data[key]


def unique(rows, name):
    found = [r for r in rows if r["name"] == name]
    require(len(found) == 1, f"Expected one {name}, got {len(found)}")
    return found[0]


def artifact(rows, run, attempt, platform, release, expected=None, *, trace=False):
    kind = "trace" if trace else "release" if release else "browser"
    prefix = f"zan-{kind}-{platform}-attempt-"
    exact_name = f"{prefix}{attempt}"
    exact = [r for r in rows if r["name"] == exact_name]
    if exact:
        require(len(exact) == 1, f"Expected one {exact_name}, got {len(exact)}")
        row = exact[0]
    elif attempt > 1:
        pattern = re.compile(rf"^{re.escape(prefix)}([1-9][0-9]*)$")
        prior = []
        for candidate in rows:
            if (candidate.get("workflow_run") or {}).get("id") != run or candidate.get("expired") is not False:
                continue
            match = pattern.fullmatch(candidate.get("name", ""))
            if match is None:
                continue
            prior_attempt = int(match.group(1))
            if 1 <= prior_attempt < attempt:
                prior.append((prior_attempt, candidate))
        require(
            bool(prior),
            f"Missing build artifact {exact_name} (and no prior attempt 1..{attempt - 1} in run {run})",
        )
        best_attempt = max(k for k, _ in prior)
        best = [candidate for k, candidate in prior if k == best_attempt]
        require(len(best) == 1, f"Expected one {prefix}{best_attempt}, got {len(best)}")
        row = best[0]
    else:
        require(False, f"Missing build artifact {exact_name} in run {run}")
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
            else {"win32-x64": win_candidate.libraries()}[platform])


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
        api_path = f"artifacts/{row['id']}/zip"
        max_attempts = len(DOWNLOAD_RETRY_DELAYS) + 1
        for attempt in range(1, max_attempts + 1):
            try:
                with _open_url(api_path, timeout=60) as resp, archive.open("wb") as out:
                    shutil.copyfileobj(resp, out, length=256 * 1024)
                break
            except (urllib.error.URLError, TimeoutError, OSError) as exc:
                detail_parts = []
                if isinstance(exc, urllib.error.HTTPError):
                    detail_parts.append(f"HTTP {exc.code} {exc.reason}".strip())
                    try:
                        body = exc.read(512).decode("utf-8", errors="replace").strip()
                    except Exception:
                        body = ""
                    if body:
                        detail_parts.append(body)
                else:
                    msg = str(getattr(exc, "reason", exc) or exc).strip()
                    if msg:
                        detail_parts.append(msg)
                detail = f": {': '.join(detail_parts)}" if detail_parts else ""
                if attempt < max_attempts:
                    delay = DOWNLOAD_RETRY_DELAYS[attempt - 1]
                    print(
                        f"artifact {row['id']} download attempt {attempt}/{max_attempts} failed"
                        f"{detail}; retrying in {delay}s",
                        file=log if log is not None else sys.stderr,
                        flush=True,
                    )
                    time.sleep(delay)
                else:
                    print(
                        f"artifact {row['id']} download attempt {attempt}/{max_attempts} failed"
                        f"{detail}",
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
PIP_SITE_MARKER = ".zan-site-ok"
PIP_SITE_PTH = "zan-browser-site.pth"
_SITE_IMPORT_CHECK = r"""
import os, sys
root = os.path.normcase(os.path.realpath(sys.argv[1]))
def inside(mod):
    path = getattr(mod, "__file__", None)
    if not path:
        raise AssertionError(f"{mod.__name__} missing __file__")
    real = os.path.normcase(os.path.realpath(path))
    if os.path.commonpath([root, real]) != root:
        raise AssertionError(f"{mod.__name__} loaded outside {sys.argv[1]}: {path}")
import psutil, websocket
inside(psutil)
inside(websocket)
if sys.platform == "win32":
    import comtypes, pywintypes, win32api, win32gui, win32process
    from pywinauto import Desktop, ElementNotFoundError, controls, keyboard, mouse, uia_element_info
    for mod in (comtypes, pywintypes, win32api, win32gui, win32process, uia_element_info):
        inside(mod)
    _ = (Desktop, ElementNotFoundError, controls, keyboard, mouse)
elif sys.platform == "darwin":
    import ApplicationServices
    inside(ApplicationServices)
print("SITE_IMPORT_OK")
"""


def _requirements_sha256():
    return hashlib.sha256(Path(PIP_REQUIREMENTS).read_bytes()).hexdigest()


def _site_pth_path():
    return Path(sysconfig.get_path("purelib")) / PIP_SITE_PTH


def _activate_site_dir(site_dir):
    pth = _site_pth_path()
    pth.parent.mkdir(parents=True, exist_ok=True)
    resolved = str(Path(site_dir).resolve())
    pth.write_text(f"import site; site.addsitedir({resolved!r})\n", encoding="utf-8")
    return pth


def _remove_site_pth(pth=None):
    target = pth if pth is not None else _site_pth_path()
    target.unlink(missing_ok=True)


def _verify_site_imports(site_dir, log):
    env = {**os.environ, "PYTHONDONTWRITEBYTECODE": "1"}
    return subprocess.run(
        [sys.executable, "-c", _SITE_IMPORT_CHECK, str(Path(site_dir).resolve())],
        stdout=log,
        stderr=subprocess.STDOUT,
        env=env,
    ).returncode


def build_site_dir(site_dir, log, *, keep_pth=False):
    site_path = Path(site_dir)
    if site_path.exists():
        shutil.rmtree(site_path)
    site_path.mkdir(parents=True, exist_ok=True)
    req_hash = _requirements_sha256()
    rc = subprocess.run(
        [sys.executable, *PIP_INSTALL_ARGS, "--target", str(site_path), "-r", PIP_REQUIREMENTS],
        stdout=log,
        stderr=subprocess.STDOUT,
    ).returncode
    if rc != 0 or not any(site_path.iterdir()):
        shutil.rmtree(site_path, ignore_errors=True)
        return rc or 1
    pth = None
    try:
        pth = _activate_site_dir(site_path)
        rc = _verify_site_imports(site_path, log)
        if rc != 0:
            _remove_site_pth(pth)
            shutil.rmtree(site_path, ignore_errors=True)
            return rc
        (site_path / PIP_SITE_MARKER).write_text(f"{req_hash}\n", encoding="utf-8")
        if not keep_pth:
            _remove_site_pth(pth)
        return 0
    except Exception as exc:
        if pth is not None:
            _remove_site_pth(pth)
        shutil.rmtree(site_path, ignore_errors=True)
        log.write(f"pip site build error: {exc}\n")
        log.flush()
        return 1


def install_requirements(log, *, site_dir=None, cache_hit=False, build_site=False):
    def run_pip(args):
        return subprocess.run([sys.executable, *args], stdout=log, stderr=subprocess.STDOUT).returncode

    if cache_hit and site_dir:
        site_path = Path(site_dir)
        marker = site_path / PIP_SITE_MARKER
        pth = None
        try:
            want_hash = _requirements_sha256()
            got_hash = marker.read_text(encoding="utf-8").strip() if marker.is_file() else ""
            if site_path.is_dir() and got_hash == want_hash:
                pth = _activate_site_dir(site_path)
                log.write("pip_mode=site-hit\n")
                log.flush()
                return 0, False
            reason = "missing directory" if not site_path.is_dir() else "marker mismatch"
        except Exception as exc:
            if pth is not None:
                _remove_site_pth(pth)
            reason = str(exc)
        log.write(f"pip site cache invalid ({reason}); falling back to online pip install\n")
        log.flush()
        _remove_site_pth()
        rc = run_pip([*PIP_INSTALL_ARGS, "-r", PIP_REQUIREMENTS])
        return rc, False

    if build_site and site_dir:
        log.write("pip_mode=site-build\n")
        log.flush()
        rc = build_site_dir(site_dir, log, keep_pth=True)
        if rc == 0:
            return 0, True
        log.write(f"pip site build failed (exit {rc}); falling back to online pip install\n")
        log.flush()
        _remove_site_pth()
        return run_pip([*PIP_INSTALL_ARGS, "-r", PIP_REQUIREMENTS]), False

    log.write("pip_mode=online\n")
    log.flush()
    return run_pip([*PIP_INSTALL_ARGS, "-r", PIP_REQUIREMENTS]), False


def prefetch(platform, art_id, digest, trace_id="", trace_digest=""):
    t0 = time.monotonic()
    runner_temp = Path(os.environ["RUNNER_TEMP"])
    log_dir = runner_temp / "zan-prep-logs"
    Path("ui/out/trace").mkdir(parents=True, exist_ok=True)
    log_dir.mkdir(parents=True, exist_ok=True)
    site_dir = os.environ.get("PIP_SITE_DIR") or None
    cache_hit = os.environ.get("PIP_CACHE_HIT") == "true"
    build_site = os.environ.get("GITHUB_REF") == "refs/heads/main" and not cache_hit and bool(site_dir)
    run, attempt = int(os.environ["GITHUB_RUN_ID"]), int(os.environ["GITHUB_RUN_ATTEMPT"])

    def run_cmd(name, cmd, *, env=None):
        start_ms = (time.monotonic() - t0) * 1000
        log_path = log_dir / f"{name}.log"
        with log_path.open("w", encoding="utf-8", errors="replace") as log:
            rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, env=env).returncode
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
            rc, save_site = install_requirements(
                log, site_dir=site_dir, cache_hit=cache_hit, build_site=build_site,
            )
        end_ms = (time.monotonic() - t0) * 1000
        return "pip", rc, start_ms, end_ms, log_path, save_site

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

    sync_env = {**os.environ, "ZAN_SYNC_SPAWN_MS": str(int(time.time() * 1000))}
    with ThreadPoolExecutor(max_workers=3) as pool:
        art_future = pool.submit(run_artifacts_task)
        pip_future = pool.submit(run_pip_task)
        sync_future = pool.submit(
            run_cmd, "sync", ["node", "engine/scripts/sync-engine.mjs", "--platform", platform, "--no-delta"],
            env=sync_env,
        )
        art_results = art_future.result()
        results = [art_results[0], pip_future.result(), sync_future.result(), *art_results[1:]]

    total_ms = (time.monotonic() - t0) * 1000
    status = 0
    save_pip_site = False
    summary = [f"total={total_ms:.0f}ms", f"records_ms={records_ms:.0f}ms"]
    for name, rc, start_ms, end_ms, log_path, save_site in results:
        dur_ms = end_ms - start_ms
        summary.append(f"{name}={dur_ms:.0f}ms")
        print(
            f"::group::prefetch {name} (exit {rc}, start=+{start_ms:.0f}ms end=+{end_ms:.0f}ms dur={dur_ms:.0f}ms)",
            flush=True,
        )
        if log_path.exists():
            print(log_path.read_text(encoding="utf-8", errors="replace"), end="", flush=True)
        print("::endgroup::", flush=True)
        if name == "pip" and save_site:
            save_pip_site = True
        if rc != 0 and status == 0:
            status = rc
    print(f"[timing] prefetch {' '.join(summary)}", flush=True)
    if status != 0:
        sys.exit(status)
    if gh_env := os.environ.get("GITHUB_ENV"):
        with open(gh_env, "a", encoding="utf-8") as stream:
            stream.write("ZAN_PREFETCHED=1\n")
    if save_pip_site and (gh_out := os.environ.get("GITHUB_OUTPUT")):
        with open(gh_out, "a", encoding="utf-8") as stream:
            stream.write("save_pip_site=1\n")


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
        for label in ("desktop", "desktop-layout"):
            for item in [r for r in jobs if r["name"] == f"Browser {platform} / {label}"]:
                require((item["run_id"], item["run_attempt"]) == (run, attempt)
                        and item.get("conclusion") == "skipped",
                        f"Expected {label} job to be skipped in soak mode, got {item.get('conclusion')!r}")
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

    require(release, "Wall clock check only runs for release or soak runs")

    for label in ("soak", "desktop-layout"):
        for item in [r for r in jobs if r["name"] == f"Browser {platform} / {label}"]:
            require((item["run_id"], item["run_attempt"]) == (run, attempt)
                    and item.get("conclusion") == "skipped",
                    f"Unexpected {label} job run in default mode: {item.get('conclusion')!r}")

    item = job("desktop")
    start, end = seconds(item, "started_at"), seconds(item, "completed_at")
    verify = step(item, f"Verify artifact {row['id']} {row['digest']}")
    uninstall = None
    if platform == "win32-x64":
        step(item, "Install candidate Setup")
        if publish:
            step(item, "Verify installed signatures")
        uninstall = step(item, "Uninstall candidate")
    else:
        step(item, "Unpack candidate app")
    prep = step(item, "Prepare browser")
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


def judge_desktop_split(
    platform,
    version,
    repeats,
    suites,
    tier,
    sync_five_scopes,
    desktop_result,
    desktop_layout_result,
):
    """Fail-closed gate for browser-desktops.yml's desktop + desktop-layout split."""
    errors = []
    if platform not in ("darwin-arm64", "win32-x64"):
        errors.append(f"invalid platform={platform!r}")
    if tier not in ("smoke", "full"):
        errors.append(f"invalid tier={tier!r}")
    sync_flag = sync_five_scopes if isinstance(sync_five_scopes, bool) else str(sync_five_scopes).strip().lower() == "true"
    expect_desktop = (str(repeats) == "1" and str(suites) == "all" and not sync_flag)
    expect_layout = (
        expect_desktop
        and not str(version or "").strip()
        and platform == "win32-x64"
        and tier == "full"
    )
    want_desktop = "success" if expect_desktop else "skipped"
    want_layout = "success" if expect_layout else "skipped"
    if desktop_result != want_desktop:
        errors.append(f"desktop: expected {want_desktop!r}, got {desktop_result!r}")
    if desktop_layout_result != want_layout:
        errors.append(f"desktop-layout: expected {want_layout!r}, got {desktop_layout_result!r}")
    return len(errors) == 0, errors


def main(mode, *args):
    if mode == "check-split":
        ok, errors = judge_desktop_split(
            platform=os.environ.get("PLATFORM", ""),
            version=os.environ.get("ZAN_VERSION", ""),
            repeats=os.environ.get("REPEATS", "1"),
            suites=os.environ.get("SUITES", "all"),
            tier=os.environ.get("BROWSER_TIER", "full"),
            sync_five_scopes=os.environ.get("SYNC_FIVE_SCOPES", "false"),
            desktop_result=os.environ.get("DESKTOP_RESULT", ""),
            desktop_layout_result=os.environ.get("DESKTOP_LAYOUT_RESULT", ""),
        )
        if not ok:
            for err in errors:
                print(f"FAIL  {err}", file=sys.stderr)
            sys.exit(1)
        print(
            f"ok    desktop-gate ({os.environ.get('PLATFORM', '')} tier={os.environ.get('BROWSER_TIER', '')}): "
            f"desktop={os.environ.get('DESKTOP_RESULT', '')} desktop-layout={os.environ.get('DESKTOP_LAYOUT_RESULT', '')}",
            flush=True,
        )
        return
    if mode == "verify-trace":
        (platform,) = args
        require(not os.environ.get("ZAN_VERSION"), "Trace is CI only")
        verify_library_dir("ui/out/trace", platform, trace=True)
        return
    if mode == "seed-site":
        (site_dir,) = args
        rc = build_site_dir(site_dir, sys.stdout, keep_pth=False)
        if rc != 0:
            sys.exit(rc)
        return
    if mode == "prefetch":
        require(not os.environ.get("ZAN_VERSION"), "Prefetch is CI only")
        prefetch(*args)
        return
    run, attempt = int(os.environ["GITHUB_RUN_ID"]), int(os.environ["GITHUB_RUN_ATTEMPT"])
    if mode == "stage":
        run, attempt = map(int, args)
        source = api_json(f"runs/{run}")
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
