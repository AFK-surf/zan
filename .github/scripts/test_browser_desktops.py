"""Offline job, artifact and workflow fixtures. No Actions calls or release builds."""
from contextlib import redirect_stderr, redirect_stdout
from datetime import datetime, timezone
import hashlib
import io
import os
import re
from pathlib import Path, PureWindowsPath
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
import urllib.error
import zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import browser_desktops as gates


def stamp(seconds):
    return datetime.fromtimestamp(seconds, timezone.utc).isoformat()


def step(name, start=0, end=1):
    return dict(name=name, conclusion="success", started_at=stamp(start), completed_at=stamp(end))


def fixture(platform, skew=0):
    row = dict(id=31, digest="sha256:" + "b"*64, name=f"zan-release-{platform}-attempt-2",
               workflow_run={"id": 42}, expired=False)
    items = [
        step(f"Verify artifact 31 {row['digest']}", 0, 4),
        step("Prepare browser", 5, 20),
        step("Run profiles", 20, 180),
        step("Run sidebar", 180, 236),
        step("Run layout", 236, 356),
    ]
    end = 366
    if platform == "win32-x64":
        items.extend([step("Install candidate Setup"), step("Verify installed signatures"),
                      step("Uninstall candidate", end - 5, end)])
    else:
        items.append(step("Unpack candidate app"))
    jobs = [
        dict(name=f"Browser {platform} / desktop", status="completed", conclusion="success",
             run_id=42, run_attempt=2, created_at=stamp(0), started_at=stamp(0),
             completed_at=stamp(end), steps=items),
        dict(name=f"Browser {platform} / Wall clock", status="completed", conclusion="success",
             run_id=42, run_attempt=2, created_at=stamp(0), started_at=stamp(end + 1),
             completed_at=stamp(end + 2), steps=[step("Check both desktops")]),
    ]
    return row, jobs


def ci_fixture(platform, skew=0):
    row, jobs = fixture(platform, skew)
    row["name"] = f"zan-browser-{platform}-attempt-2"
    trace = dict(id=32, digest="sha256:" + "a"*64)
    d = jobs[0]
    d["steps"] = [
        *d["steps"][:2],
        step(f"Verify trace 32 {trace['digest']}", 20, 21),
        step("Run browser suites", 21, 320),
    ]
    d["completed_at"] = stamp(330)
    return row, jobs, trace


def workflow_script(body, step):
    run = body.split(f"- name: {step}\n", 1)[1].split("run: |\n", 1)[1]
    lines = []
    for line in run.splitlines():
        if line and not line.startswith("          "):
            break
        lines.append(line[10:])
    return "\n".join(lines) + "\n"



class DesktopTest(unittest.TestCase):
    def check(self, platform="win32-x64", skew=0, change=lambda jobs: None):
        row, jobs = fixture(platform, skew)
        change(jobs)
        with redirect_stdout(io.StringIO()) as out:
            gates.check(jobs, 42, 2, platform, row, True, publish=True)
        return out.getvalue()

    def test_wall_clock_measures_folded_desktop_job(self):
        for platform in ("darwin-arm64", "win32-x64"):
            self.assertIn("prepare 20s, profiles 160s, layout 120s, wall 366s", self.check(platform))

            def healthy_at_cap(jobs):
                jobs[0]["completed_at"] = stamp(480)
                if platform == "win32-x64":
                    jobs[0]["steps"][-1] = step("Uninstall candidate", 475, 480)

            self.assertIn("wall 480s", self.check(platform, change=healthy_at_cap))
            with self.assertRaisesRegex(ValueError, "481s"):
                self.check(platform, change=lambda js: js[0].update(completed_at=stamp(481)))

    def test_release_rejects_ci_only_steps_and_wall_clock_rejects_default_ci(self):
        for platform in ("darwin-arm64", "win32-x64"):
            # Release rejects CI-only steps and trace steps.
            with self.assertRaisesRegex(ValueError, "Unexpected CI-only step"):
                self.check(platform, change=lambda js: js[0]["steps"].insert(3, step("Run browser suites")))
            with self.assertRaisesRegex(ValueError, "Unexpected CI-only step"):
                self.check(platform, change=lambda js: js[0]["steps"].insert(3, step("Run multiselect")))
            with self.assertRaisesRegex(ValueError, "Unexpected trace"):
                self.check(platform, change=lambda js: js[0]["steps"].append(step("Run trace")))

            # Default non-soak CI skips Wall clock; calling check() directly fails closed.
            row, jobs, trace = ci_fixture(platform)
            with self.assertRaisesRegex(ValueError, "Wall clock check only runs for release or soak runs"):
                gates.check(jobs, 42, 2, platform, row, False, trace=trace)

    def test_sidebar_and_layout_required_for_new_and_reused_releases(self):
        for platform in ("win32-x64", "darwin-arm64"):
            row, jobs = fixture(platform)
            steps = jobs[0]["steps"]
            sidebar = steps.pop(3)
            for publish in (False, True):
                for extra in ([], [sidebar, sidebar], [dict(sidebar, conclusion="skipped")],
                              [dict(sidebar, conclusion="failure")], [dict(sidebar, started_at=stamp(179))]):
                    with self.subTest(platform=platform, publish=publish, extra=extra), \
                            redirect_stdout(io.StringIO()), self.assertRaises(ValueError):
                        gates.check([dict(jobs[0], steps=steps[:3] + extra + steps[3:]), *jobs[1:]], 42, 2, platform, row,
                                    True, publish=publish)
            steps.insert(3, sidebar)
            with redirect_stdout(io.StringIO()):
                if platform == "win32-x64":
                    with patch.dict(steps[-1], started_at=stamp(355)), self.assertRaisesRegex(
                            ValueError, "before uninstall"):
                        gates.check(jobs, 42, 2, platform, row, True)
                with patch.dict(steps[4], started_at=stamp(235)), self.assertRaisesRegex(
                        ValueError, "Invalid layout timings"):
                    gates.check(jobs, 42, 2, platform, row, True)

    def test_sidebar_limit_inside_platform_wall(self):
        row, jobs = fixture("darwin-arm64")
        jobs[0]["steps"][2] = step("Run profiles", 20, 170)
        jobs[0]["steps"][3] = step("Run sidebar", 170, 290)
        jobs[0]["steps"][4] = step("Run layout", 290, 410)
        jobs[0]["completed_at"] = stamp(420)
        with redirect_stdout(io.StringIO()):
            gates.check(jobs, 42, 2, "darwin-arm64", row, True, publish=True)
            jobs[0]["steps"][3]["completed_at"] = stamp(291)
            jobs[0]["steps"][4]["started_at"] = stamp(291)
            with self.assertRaisesRegex(ValueError, "Sidebar exceeded 120s"):
                gates.check(jobs, 42, 2, "darwin-arm64", row, True, publish=True)

    def test_suite_budgets(self):
        for platform, index, end in (("darwin-arm64", 2, 181), ("darwin-arm64", 4, 357), ("win32-x64", 4, 357)):
            with self.subTest(platform=platform, index=index, end=end), \
                    self.assertRaisesRegex(ValueError, "exceeded"):
                self.check(platform, change=lambda js: js[0]["steps"][index].update(completed_at=stamp(end)))

    def test_release_windows_profiles_budget_allows_install_and_signing(self):
        def set_win_profiles(jobs, prepare, tests):
            finish = prepare + tests
            jobs[0]["steps"][1] = step("Prepare browser", 40, prepare)
            jobs[0]["steps"][2] = step("Run profiles", prepare, finish)
            jobs[0]["steps"][3] = step("Run sidebar", finish, finish + 10)
            jobs[0]["steps"][4] = step("Run layout", finish + 10, finish + 60)
            jobs[0]["steps"][-1] = step("Uninstall candidate", finish + 65, finish + 70)
            jobs[0]["completed_at"] = stamp(finish + 70)

        out = self.check("win32-x64", change=lambda js: set_win_profiles(js, 52, 131))
        self.assertIn("prepare 52s, profiles 131s, layout 50s", out)
        with self.assertRaisesRegex(ValueError, "profiles exceeded 180s"):
            self.check("win32-x64", change=lambda js: set_win_profiles(js, 52, 189))
        with self.assertRaisesRegex(ValueError, "Profiles including preparation exceeded 240s"):
            self.check("win32-x64", change=lambda js: set_win_profiles(js, 61, 180))
        with self.assertRaisesRegex(ValueError, "Profiles including preparation exceeded 180s"):
            def mac_over(jobs):
                jobs[0]["steps"][2] = step("Run profiles", 20, 181)
                jobs[0]["steps"][3] = step("Run sidebar", 181, 236)
                jobs[0]["steps"][4] = step("Run layout", 236, 356)
            self.check("darwin-arm64", change=mac_over)

    def test_incomplete_wrong_attempt_and_unsuccessful_jobs(self):
        for index in range(2):
            for bad in (dict(run_attempt=1), dict(run_id=41), dict(status="in_progress"),
                        dict(conclusion="skipped"), dict(conclusion="failure"), dict(conclusion="cancelled")):
                with self.assertRaises(ValueError):
                    self.check(change=lambda js: js[index].update(bad))
            with self.assertRaises(ValueError):
                self.check(change=lambda js: js.pop(index))
            with self.assertRaises(ValueError):
                self.check(change=lambda js: js.append(js[index]))

    def test_steps_required_on_each_desktop(self):
        for platform in ("darwin-arm64", "win32-x64"):
            for index, job in enumerate(fixture(platform)[1]):
                for i, item in enumerate(job["steps"]):
                    with self.subTest(platform=platform, job=index, step=item["name"]), self.assertRaises(ValueError):
                        self.check(platform, change=lambda js: js[index]["steps"][i].update(conclusion="skipped"))

    def test_duplicate_step_and_mixed_artifacts(self):
        with self.assertRaises(ValueError):
            self.check(change=lambda js: js[0]["steps"].append(js[0]["steps"][2]))
        for part, other in (("31", "32"), ("b"*64, "a"*64)):
            def swap(jobs):
                s = jobs[0]["steps"][0]
                s["name"] = s["name"].replace(part, other)
            with self.assertRaises(ValueError):
                self.check(change=swap)

    def test_attempt_bound_artifact(self):
        platform = "darwin-arm64"
        row, _ = fixture(platform)
        def select(rows):
            return gates.artifact(rows, 42, 2, platform, True, ("31", row["digest"]))
        self.assertEqual(select([row]), row)
        for rows in ([], [row, row], [dict(row, expired=True)], [dict(row, workflow_run={"id": 43})],
                     [dict(row, name=row["name"][:-1]+"3")], [dict(row, id=32)],
                     [dict(row, digest="")], [dict(row, digest="sha256:" + "9"*64)]):
            with self.assertRaises(ValueError):
                select(rows)

    def test_artifact_prefers_exact_attempt_over_prior_attempt(self):
        platform = "win32-x64"
        a1 = dict(id=30, digest="sha256:" + "a" * 64, name=f"zan-browser-{platform}-attempt-1",
                  workflow_run={"id": 42}, expired=False)
        a2 = dict(id=31, digest="sha256:" + "b" * 64, name=f"zan-browser-{platform}-attempt-2",
                  workflow_run={"id": 42}, expired=False)
        self.assertEqual(gates.artifact([a1, a2], 42, 2, platform, False, ("31", a2["digest"])), a2)
        with self.assertRaisesRegex(ValueError, "Wrong run or expired"):
            gates.artifact([a1, dict(a2, expired=True)], 42, 2, platform, False, ("31", a2["digest"]))

    def test_artifact_falls_back_to_highest_prior_attempt_on_rerun(self):
        platform = "win32-x64"
        a1 = dict(id=30, digest="sha256:" + "a" * 64, name=f"zan-browser-{platform}-attempt-1",
                  workflow_run={"id": 42}, expired=False)
        a2 = dict(id=31, digest="sha256:" + "b" * 64, name=f"zan-browser-{platform}-attempt-2",
                  workflow_run={"id": 42}, expired=False)
        self.assertEqual(gates.artifact([a1], 42, 2, platform, False, ("30", a1["digest"])), a1)
        self.assertEqual(gates.artifact([a1, a2], 42, 3, platform, False, ("31", a2["digest"])), a2)
        self.assertEqual(
            gates.artifact([a1, dict(a2, expired=True)], 42, 3, platform, False, ("30", a1["digest"])),
            a1,
        )

    def test_artifact_fallback_fails_on_missing_wrong_run_or_duplicate_prior(self):
        platform = "win32-x64"
        a1 = dict(id=30, digest="sha256:" + "a" * 64, name=f"zan-browser-{platform}-attempt-1",
                  workflow_run={"id": 42}, expired=False)
        for rows in (
            [],
            [dict(a1, workflow_run={"id": 99})],
            [dict(a1, expired=True)],
            [dict(a1, name=f"zan-browser-{platform}-attempt-3")],
        ):
            with self.subTest(rows=rows), self.assertRaisesRegex(ValueError, "run 42"):
                gates.artifact(rows, 42, 2, platform, False, ("30", a1["digest"]))
        with self.assertRaisesRegex(ValueError, "run 42"):
            gates.artifact([], 42, 1, platform, False, ("30", a1["digest"]))
        with self.assertRaisesRegex(ValueError, "got 2"):
            gates.artifact([a1, dict(a1, id=31)], 42, 2, platform, False, ("30", a1["digest"]))

    def test_windows_zip_path_for_git_bash(self):
        # sha256sum escapes a backslash in the filename by prefixing the hash with another.
        row, _ = fixture("win32-x64")
        archive = PureWindowsPath(r"D:\runner temp\candidate.zip")
        bash = r"C:\Program Files\Git\usr\bin\bash.exe"
        with patch.object(sys, "platform", "win32"), \
                patch.dict("os.environ", ZAN_GIT_BASH=bash, PATH=r"C:\Windows\System32"), \
                patch.object(gates, "Path", return_value=archive), \
                patch.object(PureWindowsPath, "open", create=True, return_value=io.BytesIO()), \
                patch.object(gates, "_open_url", side_effect=lambda *_a, **_k: io.BytesIO(b"zip")), \
                patch.object(subprocess, "run") as run, patch.object(zipfile, "ZipFile") as z:
            z.return_value.__enter__.return_value.namelist.return_value = ["setup.exe"]
            gates.download(row, "stage-win")
        self.assertEqual(run.call_args.args[0], [
            bash, ".github/scripts/verify-reuse-run-sha.sh", "--verify-zip-digest",
            row["name"], "31", row["digest"], "D:/runner temp/candidate.zip",
        ])

    def test_windows_never_searches_path_for_bash(self):
        row, _ = fixture("win32-x64")
        for bash in (None, "", "bash", "bash.exe", r"bin\bash.exe", r"C:\Git\bin\sh.exe"):
            env = {"PATH": r"C:\Windows\System32"}
            if bash is not None:
                env["ZAN_GIT_BASH"] = bash
            with self.subTest(bash=bash), patch.object(sys, "platform", "win32"), \
                    patch.dict("os.environ", env, clear=True), patch.object(subprocess, "run") as run:
                with self.assertRaisesRegex(ValueError, "ZAN_GIT_BASH"):
                    gates.download(row, "stage-win")
                run.assert_not_called()

    def test_verify_download_before_extracting(self):
        row, _ = fixture("win32-x64")
        with tempfile.TemporaryDirectory() as tmp:
            for name in ("nested/bad", "../bad", "good.dll"):
                archive = Path(tmp, "fixture.zip")
                with zipfile.ZipFile(archive, "w") as z:
                    z.writestr(name, "fixture")
                data = archive.read_bytes()
                row["digest"] = "sha256:" + hashlib.sha256(data).hexdigest()
                with patch.object(gates, "_open_url", side_effect=lambda *_a, **_k: io.BytesIO(data)):
                    dest = Path(tmp, "out")
                    if name != "good.dll":
                        with self.assertRaises(ValueError):
                            gates.download(row, dest)
                        continue
                    with self.assertRaises(subprocess.CalledProcessError):
                        gates.download(dict(row, digest="sha256:" + "0"*64), dest)
                    self.assertFalse(dest.exists())
                    gates.download(row, dest)
                    self.assertEqual((dest / name).read_text(), "fixture")

    def test_download_retries_transient_failure_and_overwrites_partial_archive(self):
        row, _ = fixture("win32-x64")
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp, "fixture.zip")
            with zipfile.ZipFile(archive, "w") as z:
                z.writestr("good.dll", "fixture")
            good_bytes = archive.read_bytes()
            row["digest"] = "sha256:" + hashlib.sha256(good_bytes).hexdigest()
            class PartialStream(io.BytesIO):
                def __init__(self, prefix, err):
                    super().__init__(prefix)
                    self._err = err
                    self._raised = False

                def read(self, size=-1):
                    chunk = super().read(size)
                    if chunk:
                        return chunk
                    if not self._raised:
                        self._raised = True
                        raise self._err
                    return b""

            responses = [
                PartialStream(b"corrupt-partial-zip-1", TimeoutError("read tcp timed out")),
                PartialStream(b"corrupt-partial-zip-2", urllib.error.URLError("tls handshake timeout")),
                io.BytesIO(good_bytes),
            ]
            sleeps = []
            dest = Path(tmp, "out")
            with (patch.object(gates, "_open_url", side_effect=responses) as fetch,
                  patch.object(gates.time, "sleep", side_effect=sleeps.append), redirect_stderr(io.StringIO())):
                gates.download(row, dest)
            self.assertEqual(fetch.call_count, 3)
            self.assertEqual(sleeps, [2, 5])
            self.assertEqual((dest / "good.dll").read_text(), "fixture")

    def test_download_fails_after_exhausting_retries(self):
        row, _ = fixture("win32-x64")
        with tempfile.TemporaryDirectory() as tmp:
            def unavailable(*args, **kwargs):
                raise urllib.error.HTTPError("https://api.github.com/repos/x/y/actions/artifacts/31/zip",
                                             502, "Bad Gateway", None, io.BytesIO(b"upstream reset"))
            sleeps = []
            dest = Path(tmp, "out")
            with (patch.object(gates, "_open_url", side_effect=unavailable) as fetch,
                  patch.object(gates.time, "sleep", side_effect=sleeps.append),
                  redirect_stderr(io.StringIO()), self.assertRaises(urllib.error.HTTPError)):
                gates.download(row, dest)
            self.assertEqual(fetch.call_count, 3)
            self.assertEqual(sleeps, [2, 5])
            self.assertFalse(dest.exists())

    def test_http_client_strips_auth_on_cross_origin_redirect_and_refuses_downgrade(self):
        import urllib.request

        received = []

        class TargetHandler(BaseHTTPRequestHandler):
            def do_GET(self):
                received.append(("target", dict(self.headers)))
                self.send_response(200)
                self.end_headers()
                self.wfile.write(b"payload")

            def log_message(self, *_args):
                pass

        target_srv = ThreadingHTTPServer(("127.0.0.1", 0), TargetHandler)
        target_port = target_srv.server_address[1]

        class OriginHandler(BaseHTTPRequestHandler):
            def do_GET(self):
                received.append(("origin", dict(self.headers)))
                self.send_response(302)
                self.send_header("Location", f"http://127.0.0.1:{target_port}/blob.zip")
                self.end_headers()

            def log_message(self, *_args):
                pass

        origin_srv = ThreadingHTTPServer(("127.0.0.1", 0), OriginHandler)
        origin_port = origin_srv.server_address[1]
        t1 = threading.Thread(target=target_srv.serve_forever, daemon=True)
        t2 = threading.Thread(target=origin_srv.serve_forever, daemon=True)
        t1.start()
        t2.start()
        try:
            opener = urllib.request.build_opener(gates._StripAuthRedirectHandler())
            req = urllib.request.Request(
                f"http://127.0.0.1:{origin_port}/zip",
                headers={
                    "Authorization": "Bearer secret-tok",
                    "Accept": "application/vnd.github+json",
                    "X-GitHub-Api-Version": "2022-11-28",
                    "User-Agent": "zan-ci",
                },
            )
            with opener.open(req, timeout=5) as resp:
                self.assertEqual(resp.read(), b"payload")
            self.assertEqual([r[0] for r in received], ["origin", "target"])
            self.assertEqual(received[0][1].get("Authorization"), "Bearer secret-tok")
            target_keys = {k.lower() for k in received[1][1]}
            self.assertNotIn("authorization", target_keys)
            self.assertNotIn("x-github-api-version", target_keys)
            self.assertNotIn("accept", target_keys)
            self.assertEqual(received[1][1].get("User-Agent"), "zan-ci")

            # HTTPS -> HTTP downgrade must fail closed.
            handler = gates._StripAuthRedirectHandler()
            https_req = urllib.request.Request("https://api.github.com/repos/AFK-surf/zan/actions/artifacts/1/zip")
            with self.assertRaisesRegex(ValueError, "insecure redirect"):
                handler.redirect_request(https_req, None, 302, "Found", {}, "http://example.invalid/blob.zip")

            # records() and api_json() use _open_url with token env and single gh auth token fallback.
            with patch.dict("os.environ", {"GITHUB_REPOSITORY": "AFK-surf/zan", "GH_TOKEN": "tok-1"}, clear=False), \
                    patch.object(gates, "_open_url", side_effect=lambda *_a, **_k: io.BytesIO(
                        b'{"total_count": 1, "artifacts": [{"id": 1}]}'
                    )):
                self.assertEqual(gates.records("runs/42/artifacts", "artifacts"), [{"id": 1}])
            with patch.object(gates, "_CACHED_GH_TOKEN", None), \
                    patch.dict("os.environ", {}, clear=True), \
                    patch.object(gates.subprocess, "check_output", return_value="fallback-tok\n") as co:
                self.assertEqual(gates._github_token(), "fallback-tok")
                self.assertEqual(gates._github_token(), "fallback-tok")
                co.assert_called_once()
        finally:
            origin_srv.shutdown()
            target_srv.shutdown()
            origin_srv.server_close()
            target_srv.server_close()

    def test_mac_remote_artifacts_require_pair_and_only_ui_can_trace(self):
        row, _ = fixture("darwin-arm64")
        mac = gates.mac_candidate
        marker = b"ZAN_TEST_ACTION_TRACE_FILE"
        with tempfile.TemporaryDirectory() as tmp, patch.object(mac, "libraries", return_value=(mac.REMOTE, mac.GPU)):
            archive = Path(tmp, "pair.zip")
            for files, trace, error in [
                ({mac.REMOTE: marker}, True, "Wrong CI library"),
                ({mac.REMOTE: marker, mac.GPU: marker}, True, "marker"),
                ({mac.REMOTE: marker, mac.GPU: b"gpu"}, False, "marker"),
                ({mac.REMOTE: marker, mac.GPU: b"gpu"}, True, None),
                ({mac.REMOTE: b"ui", mac.GPU: b"gpu"}, False, None),
            ]:
                with zipfile.ZipFile(archive, "w") as z:
                    for name, data in files.items():
                        z.writestr(name, data)
                data = archive.read_bytes()
                row["digest"] = "sha256:" + hashlib.sha256(data).hexdigest()
                with patch.object(gates, "_open_url", side_effect=lambda *_a, **_k: io.BytesIO(data)):
                    dest = Path(tmp, str(trace))
                    if error:
                        with self.assertRaisesRegex(ValueError, error):
                            gates.download(row, dest, "darwin-arm64", trace=trace)
                        self.assertFalse(dest.exists())
                    else:
                        gates.download(row, dest, "darwin-arm64", trace=trace)
                        self.assertEqual({f.name: f.read_bytes() for f in dest.iterdir()}, files)

    def test_win_remote_artifacts_require_pair_and_only_ui_can_trace(self):
        row, _ = fixture("win32-x64")
        win = gates.win_candidate
        marker = b"ZAN_TEST_ACTION_TRACE_FILE"
        pair = (win.REMOTE, win.GPU)
        with tempfile.TemporaryDirectory() as tmp, patch.object(win, "libraries", return_value=pair):
            archive = Path(tmp, "pair.zip")
            for files, trace, error in [
                ({win.REMOTE: marker}, True, "Wrong CI library"),
                ({win.LOCAL: b"shell"}, False, "Wrong CI library"),
                ({win.REMOTE: marker, win.GPU: b"gpu", win.LOCAL: b"shell"}, True, "Wrong CI library"),
                ({win.REMOTE: marker, win.GPU: marker}, True, "marker"),
                ({win.REMOTE: marker, win.GPU: b"gpu"}, False, "marker"),
                ({win.REMOTE: marker, win.GPU: b"gpu"}, True, None),
                ({win.REMOTE: b"ui", win.GPU: b"gpu"}, False, None),
            ]:
                with zipfile.ZipFile(archive, "w") as z:
                    for name, data in files.items():
                        z.writestr(name, data)
                data = archive.read_bytes()
                row["digest"] = "sha256:" + hashlib.sha256(data).hexdigest()
                with patch.object(gates, "_open_url", side_effect=lambda *_a, **_k: io.BytesIO(data)):
                    dest = Path(tmp, f"{trace}-{len(files)}-{error}")
                    if error:
                        with self.assertRaisesRegex(ValueError, error):
                            gates.download(row, dest, "win32-x64", trace=trace)
                        self.assertFalse(dest.exists())
                    else:
                        gates.download(row, dest, "win32-x64", trace=trace)
                        self.assertEqual({f.name: f.read_bytes() for f in dest.iterdir()}, files)
                        gates.verify_library_dir(dest, "win32-x64", trace=trace)
                        (dest / win.GPU).unlink()
                        with self.assertRaisesRegex(ValueError, "Wrong CI library"):
                            gates.verify_library_dir(dest, "win32-x64", trace=trace)

    def test_windows_verify_step_exports_the_current_git_bash(self):
        desktop = (Path(__file__).resolve().parents[1] / "workflows/browser-desktops.yml").read_text()
        step = desktop.split("- name: Verify artifact ", 1)[1].split("\n      - name:", 1)[0]
        setup, _ = step.split('\n          if [[ -n "$ZAN_VERSION" ]]; then', 1)
        script = setup.split("run: |\n", 1)[1]
        mock = r'''
            cygpath() {
                [[ $# == 2 && $1 == -w ]] || return 1
                printf 'C:%s\n' "$2"
            }
            RUNNER_OS=Windows
            ZAN_VERSION=""
            GITHUB_OUTPUT=/dev/null
            BASH="$1"
        '''
        path = "/Program Files/Git/usr/bin/bash"
        for suffix in ("", ".exe", ".EXE", ".eXe"):
            with self.subTest(suffix=suffix):
                result = subprocess.check_output(
                    ["bash", "-ec", mock + script + "\nprintenv ZAN_GIT_BASH", "test", path + suffix], text=True)
                self.assertEqual(result.strip(), "C:" + path + ".exe")

    def test_browser_candidate_and_trace_bindings(self):
        def jobs(workflow):
            text = (Path(__file__).resolve().parents[1] / "workflows" / (workflow + ".yml")).read_text()
            parts = re.split(r"(?m)^  ([\w-]+):$", text.split("\njobs:\n", 1)[1])
            return dict(zip(parts[1::2], parts[2::2]))

        for source, mac, win in (("ci", "native-ui", "native-ui-win"), ("release", "macos-arm64", "windows-x64")):
            workflow = jobs(source)
            for job, platform, producer in (("browser-mac", "darwin-arm64", mac), ("browser-win", "win32-x64", win)):
                inputs = dict(re.findall(r"(?m)^      (\w+): (.+)$", workflow[job].split("\n    with:\n", 1)[1]))
                self.assertEqual(inputs["platform"], platform)
                for key in ("artifact_id", "digest", "trace_id", "trace_digest"):
                    expected = None if source == "release" and key.startswith("trace") else "${{ needs." + producer + ".outputs." + key + " }}"
                    self.assertEqual(inputs.get(key), expected, (source, job, key))

    def test_browser_trace_and_cache_gates(self):
        workflow = (Path(__file__).resolve().parents[1] / "workflows/browser-desktops.yml").read_text()
        desktop, soak = workflow.split("\n  desktop:\n", 1)[1].split("\n  soak:\n", 1)
        soak = soak.split("\n  budget:\n", 1)[0]
        def field(body, name):
            return re.search(rf"(?m)^ +{name}: (.+)$", body)[1]

        self.assertEqual(field(desktop, "if"), "inputs.repeats == '1' && inputs.suites == 'all' && !inputs.sync_five_scopes")
        self.assertEqual(field(desktop.split("\n      - name: Run browser suites\n", 1)[1], "if"), "inputs.version == ''")
        for body, guard in ((desktop, "inputs.version == ''"), (soak, "inputs.suites == 'all'")):
            steps = body.split("\n      - name: ")[1:]
            verify, = [step for step in steps if step.startswith("Verify trace ")]
            self.assertEqual(field(verify, "if"), guard + " && inputs.trace_id != ''")
            self.assertEqual(field(verify, "TRACE_ID"), "${{ inputs.trace_id }}")
            self.assertEqual(field(verify, "TRACE_DIGEST"), "${{ inputs.trace_digest }}")
            save, = [step for step in steps if "uses: actions/cache/save@" in step]
            self.assertNotRegex(field(save, "if"), r"\|\|")
            self.assertTrue("github.ref == 'refs/heads/main'" in field(save, "if").split(" && "))
        trace = soak.split("\n      - name: Run trace\n", 1)[1].split("\n      - ", 1)[0]
        self.assertEqual(field(trace, "if"), "inputs.suites == 'all' && inputs.trace_id != ''")
        self.assertEqual(field(trace, "ZAN_REQUIRE_ACTION_TRACE"), "'1'")

    def test_browser_preparation_waits_for_both_ci_tasks(self):
        action = Path(__file__).resolve().parents[1] / "actions/real-browser/action.yml"
        script = action.read_text().split("run: |\n", 1)[1]
        mock = r'''
            VERSION=$1 pip_rc=$2 sync_rc=$3
            RUNNER_OS=macOS PLATFORM=darwin-arm64 RUNNER_TEMP=$PWD GITHUB_ENV=env
            # Both tasks must start before either can finish.
            mkfifo pip sync
            exec 3<>pip 4<>sync
            python() {
                if [[ "$1" == ui/scripts/real_browser/mac_candidate.py ]]; then
                    echo libzan_remote.dylib
                    return
                fi
                if [[ -z "$VERSION" ]]; then
                    echo ready >&3
                    read -rt 5 <&4 || return 99
                fi
                return "$pip_rc"
            }
            node() {
                [[ -z "$VERSION" ]] || return 98
                echo ready >&4
                read -rt 5 <&3 || return 99
                return "$sync_rc"
            }
        '''
        for version, pip, sync in [("", 0, 0), ("", 7, 0), ("", 0, 8), ("", 7, 8), ("1", 0, 8), ("1", 7, 0)]:
            with self.subTest(version=version, pip=pip, sync=sync), tempfile.TemporaryDirectory() as tmp:
                result = subprocess.run(["bash", "-ec", mock + script, "test", version, str(pip), str(sync)],
                                        cwd=tmp, timeout=15)
                env = Path(tmp, "env")
                if pip or (not version and sync):
                    self.assertIn(result.returncode, {pip, sync} - {0})
                    self.assertFalse(env.exists())
                else:
                    self.assertEqual(result.returncode, 0)
                    self.assertIn("CANDIDATE_FLAG=" + ("--exe" if version else "--ui"), env.read_text())

    def test_soak_job_budgets_alignment_and_validation(self):
        def soak_fixture(platform, *, suites="profiles", prepare=20, profiles_dur=1200,
                         multiselect_dur=20, sidebar_dur=56, layout_dur=120, trace_dur=60, tail=10):
            row, jobs, trace = ci_fixture(platform)
            skipped_desktops = [
                dict(jobs[0], status="completed", conclusion="skipped", steps=[]),
            ]
            t = prepare
            items = [
                step(f"Verify artifact 31 {row['digest']}", 0, 4),
                step("Prepare browser", 5, prepare),
                step("Run profiles", t, t + profiles_dur),
            ]
            t += profiles_dur
            items.append(step("Run multiselect", t, t + multiselect_dur))
            t += multiselect_dur
            items.append(step("Run sidebar", t, t + sidebar_dur))
            t += sidebar_dur
            if suites == "all":
                items.append(step("Run layout", t, t + layout_dur))
                t += layout_dur
                items.append(step(f"Verify trace 32 {trace['digest']}", t, t + 5))
                t += 5
                items.append(step("Run trace", t, t + trace_dur))
                t += trace_dur
            else:
                items.extend([
                    dict(step("Run layout", 0, 0), conclusion="skipped"),
                    dict(step(f"Verify trace 32 {trace['digest']}", 0, 0), conclusion="skipped"),
                    dict(step("Run trace", 0, 0), conclusion="skipped"),
                ])
            soak_job = dict(
                name=f"Browser {platform} / soak", status="completed", conclusion="success",
                run_id=42, run_attempt=2, created_at=stamp(0), started_at=stamp(0),
                completed_at=stamp(t + tail), steps=items,
            )
            return row, [*skipped_desktops, soak_job], trace

        for platform in ("darwin-arm64", "win32-x64"):
            # 8x profiles soak at exact step limit (1200s = 20m YAML cap) and within 1500s wall passes.
            row, jobs, _trace = soak_fixture(platform, suites="profiles", prepare=20, profiles_dur=1200)
            with redirect_stdout(io.StringIO()) as out:
                gates.check(jobs, 42, 2, platform, row, False, repeats=8, suites="profiles")
            self.assertIn(f"{platform} soak (profiles x8): prepare 20s, profiles 1200s", out.getvalue())

            # Exceeding the unified 1200s (20m) step cap fails even for repeats=8 (not 1440s).
            row_over, jobs_over, _ = soak_fixture(platform, suites="profiles", prepare=20, profiles_dur=1201)
            with redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, "profiles exceeded 1200s"):
                gates.check(jobs_over, 42, 2, platform, row_over, False, repeats=8, suites="profiles")

            # Exceeding profiles_total = min(1380, 180 + 1200) = 1380s fails (prepare 181s -> prep cap; 180+1200=1380 passes).
            row_tot, jobs_tot, _ = soak_fixture(platform, suites="profiles", prepare=180, profiles_dur=1200,
                                                multiselect_dur=10, sidebar_dur=10, tail=0)
            with redirect_stdout(io.StringIO()):
                gates.check(jobs_tot, 42, 2, platform, row_tot, False, repeats=8, suites="profiles")

            # Exceeding the 25m (1500s) soak job wall cap fails.
            with redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, "1501s"):
                jobs[-1]["completed_at"] = stamp(1501)
                gates.check(jobs, 42, 2, platform, row, False, repeats=8, suites="profiles")

            # suites=all with repeats=8 checks layout (limit min(1200, 120*8)=960s) and trace.
            row_all, jobs_all, trace_all = soak_fixture(platform, suites="all", prepare=20, profiles_dur=300,
                                                        layout_dur=960, trace_dur=60, tail=10)
            with redirect_stdout(io.StringIO()):
                gates.check(jobs_all, 42, 2, platform, row_all, False, trace=trace_all, repeats=8, suites="all")
            row_l_over, jobs_l_over, trace_l_over = soak_fixture(platform, suites="all", prepare=20, profiles_dur=200,
                                                                 layout_dur=961, trace_dur=60, tail=10)
            with redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, "layout exceeded 960s"):
                gates.check(jobs_l_over, 42, 2, platform, row_l_over, False, trace=trace_l_over, repeats=8, suites="all")

            # If layout or trace unexpectedly ran under suites=profiles, fail.
            row_bad, jobs_bad, _ = soak_fixture(platform, suites="profiles", prepare=20, profiles_dur=100)
            jobs_bad[-1]["steps"][-3]["conclusion"] = "success"
            with redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, "Unexpected layout or trace"):
                gates.check(jobs_bad, 42, 2, platform, row_bad, False, repeats=8, suites="profiles")

            # If a desktop job was not skipped during soak mode, fail.
            row_d, jobs_d, _ = soak_fixture(platform, suites="profiles", prepare=20, profiles_dur=100)
            jobs_d[0]["conclusion"] = "success"
            with redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, "Expected desktop job to be skipped"):
                gates.check(jobs_d, 42, 2, platform, row_d, False, repeats=8, suites="profiles")

            # Release checks can never run soak mode.
            row_rel, jobs_rel, _ = soak_fixture(platform, suites="profiles", prepare=20, profiles_dur=100)
            with self.assertRaisesRegex(ValueError, "Release checks require"):
                gates.check(jobs_rel, 42, 2, platform, row_rel, True, repeats=8, suites="profiles")
            with self.assertRaisesRegex(ValueError, "Release checks require"):
                gates.check(jobs_rel, 42, 2, platform, row_rel, True, repeats=2, suites="all")

        # Release mode fails if soak job unexpectedly ran instead of being skipped.
        row, jobs = fixture("win32-x64", skew=0)
        soak_ran = dict(jobs[0], name="Browser win32-x64 / soak", conclusion="success")
        with redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, "Unexpected soak job run"):
            gates.check([*jobs, soak_ran], 42, 2, "win32-x64", row, True)

        for bad_repeats in (0, 9, -1, True, "8"):
            with self.assertRaisesRegex(ValueError, "Invalid repeats"):
                gates.check(jobs, 42, 2, "win32-x64", row, True, repeats=bad_repeats)
        for bad_suites in ("", "layout", "both"):
            with self.assertRaisesRegex(ValueError, "Invalid suites"):
                gates.check(jobs, 42, 2, "win32-x64", row, True, suites=bad_suites)

    def test_workflow_dispatch_soak_inputs_and_zero_non_dispatch_impact(self):
        workflows = Path(__file__).resolve().parents[1] / "workflows"
        ci = (workflows / "ci.yml").read_text()
        full_bd = (workflows / "browser-desktops.yml").read_text()
        soak = full_bd.split("\n  soak:\n", 1)[1].split("\n  budget:\n", 1)[0]
        soak_script = workflow_script(ci, "Resolve browser soak inputs")
        with tempfile.TemporaryDirectory() as tmp:
            def resolve(event, repeats, suites, expected=None):
                out = Path(tmp, f"{event}-{repeats}-{suites}.out")
                res = subprocess.run(["bash", "-e", "-c", soak_script], capture_output=True, text=True,
                    env={"PATH": "/usr/bin:/bin", "EVENT_NAME": event, "INPUT_REPEATS": repeats,
                         "INPUT_SUITES": suites, "GITHUB_OUTPUT": str(out)})
                if expected is None:
                    self.assertNotEqual(res.returncode, 0, (repeats, suites))
                else:
                    self.assertEqual(res.returncode, 0, res.stderr)
                    self.assertEqual(out.read_text(), "repeats=%s\nsuites=%s\n" % expected)

            for event in ("pull_request", "push", "merge_group", "schedule"):
                resolve(event, "8", "profiles", ("1", "all"))
            for pair in (("", ""), ("1", "all"), ("3", "profiles"), ("8", "profiles"), ("4", "all")):
                resolve("workflow_dispatch", *pair, pair if pair[0] else ("1", "all"))
            for pair in (("0", "all"), ("9", "all"), ("abc", "all"), ("1", "layout"), ("8", "invalid")):
                resolve("workflow_dispatch", *pair)

        # Execute the exact Run profiles loop script from soak job with a stub python.
        run_script = workflow_script(soak, "Run profiles")
        with tempfile.TemporaryDirectory() as tmp:
            calls_log = Path(tmp, "calls.log")
            gh_out = Path(tmp, "gh.out")
            stub = (
                f'python() {{\n'
                f'  printf "args=%s gh_out=%s\\n" "$*" "${{GITHUB_OUTPUT:-}}" >> "{calls_log}"\n'
                f'  if [[ -n "${{GITHUB_OUTPUT:-}}" ]]; then echo "engine_exe=/fake/chrome" >> "$GITHUB_OUTPUT"; fi\n'
                f'}}\n'
            )
            res = subprocess.run(
                ["bash", "-e", "-c", stub + run_script],
                env={"PATH": "/usr/bin:/bin", "REPEATS": "3",
                     "CANDIDATE_FLAG": "--ui", "CANDIDATE": "ui/out/zan.dll", "GITHUB_OUTPUT": str(gh_out)},
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            calls = calls_log.read_text().splitlines()
            self.assertEqual(len(calls), 3)
            self.assertIn(f"gh_out={gh_out}", calls[0])
            self.assertTrue(calls[1].endswith("gh_out="))
            self.assertTrue(calls[2].endswith("gh_out="))
            self.assertEqual(gh_out.read_text().splitlines(), ["engine_exe=/fake/chrome"])
            for bad_r in ("0", "9", "x"):
                bad_res = subprocess.run(
                    ["bash", "-e", "-c", stub + run_script],
                    env={"PATH": "/usr/bin:/bin", "REPEATS": bad_r,
                         "CANDIDATE_FLAG": "--ui", "CANDIDATE": "ui/out/zan.dll", "GITHUB_OUTPUT": str(gh_out)},
                    capture_output=True, text=True,
                )
                self.assertNotEqual(bad_res.returncode, 0)

    def test_ci_prefetch_receipt_and_action_fast_path(self):
        workflows = Path(__file__).resolve().parents[1] / "workflows"
        action = (Path(__file__).resolve().parents[1] / "actions/real-browser/action.yml").read_text()
        action_script = action.split("run: |\n", 1)[1]
        with tempfile.TemporaryDirectory() as tmp:
            env = Path(tmp, "env")
            res = subprocess.run(
                ["bash", "-ec",
                 "python() { [[ \"$1\" == ui/scripts/real_browser/mac_candidate.py ]] || return 97; echo libzan_remote.dylib; }\n"
                 "node() { return 98; }\n" + action_script],
                env={"PATH": "/usr/bin:/bin", "RUNNER_OS": "macOS", "PLATFORM": "darwin-arm64",
                     "VERSION": "", "ZAN_PREFETCHED": "1", "RUNNER_TEMP": tmp, "GITHUB_ENV": str(env)},
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(env.read_text(), "CANDIDATE_FLAG=--ui\nCANDIDATE=ui/out/libzan_remote.dylib\n")

        full = (workflows / "browser-desktops.yml").read_text()
        desktop = full.split("\n  desktop:\n", 1)[1].split("\n  soak:\n", 1)[0]
        with tempfile.TemporaryDirectory() as tmp:
            gh_env = Path(tmp, "gh.env")
            gh_out = Path(tmp, "gh.out")
            site_dir = Path(tmp, "site")
            host_purelib = Path(tmp, "host_purelib")
            pth_path = host_purelib / gates.PIP_SITE_PTH
            called = []
            record_calls = []
            download_calls = []
            sync_envs = []
            art_row = dict(id=31, digest="sha256:" + "b" * 64, name="zan-browser-darwin-arm64-attempt-2",
                           workflow_run={"id": 42}, expired=False)
            trace_row = dict(id=32, digest="sha256:" + "a" * 64, name="zan-trace-darwin-arm64-attempt-2",
                             workflow_run={"id": 42}, expired=False)
            win_row = dict(id=31, digest="sha256:" + "b" * 64, name="zan-browser-win32-x64-attempt-2",
                           workflow_run={"id": 42}, expired=False)

            def fake_records(path, key):
                record_calls.append((path, key))
                return [art_row, trace_row, win_row]

            def fake_download(row, dest, platform=None, *, trace=False, log=None):
                download_calls.append((row["id"], dest, platform, trace, log is not None))

            def fake_run(cmd, stdout=None, stderr=None, env=None):
                called.append(cmd)
                self.assertNotIn("browser_desktops.py", " ".join(str(c) for c in cmd))
                if any("sync-engine.mjs" in str(x) for x in cmd):
                    sync_envs.append(env)
                if "--target" in cmd:
                    site_dir.mkdir(parents=True, exist_ok=True)
                    (site_dir / "demo_pkg.py").write_text("X = 1\n", encoding="utf-8")
                if stdout is not None:
                    stdout.write(f"ran {cmd}\n")
                return subprocess.CompletedProcess(cmd, 0)

            base_env = {
                "RUNNER_TEMP": tmp, "GITHUB_ENV": str(gh_env), "GITHUB_OUTPUT": str(gh_out),
                "GITHUB_RUN_ID": "42", "GITHUB_RUN_ATTEMPT": "2", "GITHUB_REPOSITORY": "AFK-surf/zan",
                "PIP_SITE_DIR": str(site_dir),
            }
            def prefetch(platform="darwin-arm64", *, trace=False, hit=True, ref="main",
                         records=fake_records, download=fake_download, run=fake_run):
                env = {**base_env, "GITHUB_REF": f"refs/heads/{ref}", "PIP_CACHE_HIT": str(hit).lower()}
                with (patch.dict("os.environ", env), patch.object(gates, "records", side_effect=records),
                      patch.object(gates, "download", side_effect=download),
                      patch.object(gates, "_site_pth_path", return_value=pth_path),
                      patch.object(gates.subprocess, "run", side_effect=run), redirect_stdout(io.StringIO())):
                    gates.prefetch(platform, "31", "b" * 64, *(("32", "a" * 64) if trace else ()))

            prefetch(trace=True, hit=False)
            self.assertEqual(record_calls, [("runs/42/artifacts", "artifacts")])
            self.assertEqual(sorted(download_calls), [
                (31, "ui/out", "darwin-arm64", False, True),
                (32, "ui/out/trace", "darwin-arm64", True, True),
            ])
            self.assertEqual((Path(tmp) / "zan-verified-trace").read_text(), f"32 sha256:{'a' * 64}\n")
            self.assertEqual(gh_env.read_text(), "ZAN_PREFETCHED=1\n")
            self.assertEqual(gh_out.read_text(), "save_pip_site=1\n")
            self.assertTrue(any("--target" in c for c in called))
            self.assertTrue(any(gates._SITE_IMPORT_CHECK in c for c in called))
            self.assertTrue(sync_envs and sync_envs[0] and int(sync_envs[0]["ZAN_SYNC_SPAWN_MS"]) > 0)
            self.assertEqual((site_dir / gates.PIP_SITE_MARKER).read_text().strip(), gates._requirements_sha256())
            self.assertIn("site.addsitedir(", pth_path.read_text())

            # Cache hit writes zan-browser-site.pth without invoking pip and never sets save_pip_site.
            called.clear()
            record_calls.clear()
            download_calls.clear()
            gh_env.write_text("")
            gh_out.write_text("")
            pth_path.unlink(missing_ok=True)
            prefetch()
            self.assertEqual(record_calls, [("runs/42/artifacts", "artifacts")])
            self.assertEqual(download_calls, [(31, "ui/out", "darwin-arm64", False, True)])
            self.assertEqual(gh_out.read_text(), "")
            self.assertFalse(any("pip" in c for c in called))
            self.assertIn("site.addsitedir(", pth_path.read_text())

            # Non-main cache miss installs online directly without building a site cache.
            called.clear()
            record_calls.clear()
            download_calls.clear()
            gh_out.write_text("")
            pth_path.unlink(missing_ok=True)
            prefetch("win32-x64", hit=False, ref="gh-readonly-queue/main/pr-1")
            self.assertEqual(record_calls, [("runs/42/artifacts", "artifacts")])
            self.assertEqual(download_calls, [(31, "ui/out", "win32-x64", False, True)])
            self.assertEqual(gh_out.read_text(), "")
            self.assertFalse(any("--target" in c for c in called))
            self.assertFalse(pth_path.exists())

            # Corrupt/mismatched site cache marker removes .pth and falls back to online pip install cleanly.
            called.clear()
            (site_dir / gates.PIP_SITE_MARKER).write_text("stale\n", encoding="utf-8")
            pth_path.write_text("stale\n", encoding="utf-8")
            prefetch("win32-x64")
            self.assertEqual(sum("pip" in c for c in called), 1)
            self.assertFalse(any("--target" in c for c in called))
            self.assertFalse(pth_path.exists())
            self.assertEqual(gh_out.read_text(), "")

            # A failed download must propagate its exit code without a receipt.
            receipt = Path(tmp) / "zan-verified-trace"
            receipt.unlink(missing_ok=True)
            def fail_trace(row, dest, platform=None, *, trace=False, log=None):
                if trace:
                    raise subprocess.CalledProcessError(7, ["verify"])
            with self.assertRaises(SystemExit) as ctx:
                prefetch(trace=True, download=fail_trace)
            self.assertEqual(ctx.exception.code, 7)
            self.assertFalse(receipt.exists())

            # records() must run concurrently with pip and sync, never blocking their start.
            pip_started, sync_started = threading.Event(), threading.Event()
            def slow_records(path, key):
                self.assertTrue(pip_started.wait(timeout=5), "pip blocked on records()")
                self.assertTrue(sync_started.wait(timeout=5), "sync blocked on records()")
                return [art_row, trace_row, win_row]
            def signal_run(cmd, stdout=None, stderr=None, env=None):
                if any("sync-engine.mjs" in str(x) for x in cmd):
                    sync_started.set()
                else:
                    pip_started.set()
                return subprocess.CompletedProcess(cmd, 0)
            prefetch(trace=True, records=slow_records, run=signal_run)

            receipt.unlink(missing_ok=True)
            with self.assertRaises(SystemExit) as ctx:
                prefetch(trace=True, records=RuntimeError("api boom"))
            self.assertEqual(ctx.exception.code, 1)
            self.assertFalse(receipt.exists())

        verify_step = desktop.split("- name: Verify trace ", 1)[1].split("\n      - name:", 1)[0]
        verify_script = verify_step.split("run: |\n", 1)[1]
        stub = 'python() { echo "$*" >> "$CALLS"; }\n'
        with tempfile.TemporaryDirectory() as tmp:
            calls = Path(tmp, "calls")
            receipt = Path(tmp, "zan-verified-trace")
            base_env = {"PATH": "/usr/bin:/bin", "RUNNER_TEMP": tmp, "PLATFORM": "win32-x64",
                        "TRACE_ID": "32", "TRACE_DIGEST": "a" * 64, "CALLS": str(calls)}
            receipt.write_text("32 sha256:" + "a" * 64 + "\n")
            res = subprocess.run(["bash", "-ec", stub + verify_script],
                                 env={**base_env, "ZAN_PREFETCHED": "1"}, capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(calls.read_text().strip(), ".github/scripts/browser_desktops.py verify-trace win32-x64")

            calls.write_text("")
            for stale in (True, False):
                if stale:
                    receipt.write_text("99 sha256:" + "b" * 64 + "\n")
                else:
                    receipt.unlink()
                res = subprocess.run(["bash", "-ec", stub + verify_script],
                                     env={**base_env, "ZAN_PREFETCHED": "1"}, capture_output=True, text=True)
                self.assertNotEqual(res.returncode, 0)
                self.assertEqual(calls.read_text(), "")

            res = subprocess.run(["bash", "-ec", stub + verify_script], env=base_env, capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(calls.read_text().strip(),
                             ".github/scripts/browser_desktops.py trace win32-x64 32 " + "a" * 64)

        # Exercise desktop raw shallow checkout script across PR/MQ/push/dispatch, env-only auth, and SHA checks.
        co_body = workflow_script(desktop, "Checkout repository")
        want_sha = "a" * 40
        wrong_sha = "b" * 40
        with tempfile.TemporaryDirectory() as tmp:
            ws = Path(tmp, "ws")
            ws.mkdir()
            git_log = Path(tmp, "git.log")
            fake_bin = Path(tmp, "bin")
            fake_bin.mkdir()
            (fake_bin / "git").write_text(
                "#!/usr/bin/env bash\n"
                "echo \"ARGS=$* CFG_COUNT=${GIT_CONFIG_COUNT:-} CFG_KEY=${GIT_CONFIG_KEY_0:-} "
                "CFG_VAL_SET=${GIT_CONFIG_VALUE_0:+1} PROMPT=${GIT_TERMINAL_PROMPT:-}\" >> \"$FAKE_GIT_LOG\"\n"
                "if [[ \"$*\" == *\"remote\" && \"$*\" != *\"add\"* && \"$*\" != *\"set-url\"* ]]; then exit 0; fi\n"
                "if [[ \"$*\" == *\"fetch \"* ]]; then\n"
                "  if [[ \"$*\" == *\"${FAKE_FAIL_SUBSTR:-__never__}\"* ]]; then exit 12; fi\n"
                "  exit 0\n"
                "fi\n"
                "if [[ \"$*\" == *\"rev-parse FETCH_HEAD\"* ]]; then echo \"${FAKE_FETCH_HEAD}\"; exit 0; fi\n"
                "if [[ \"$*\" == *\"rev-parse HEAD\"* ]]; then echo \"${FAKE_HEAD}\"; exit 0; fi\n"
                "exit 0\n",
                encoding="utf-8",
            )
            (fake_bin / "git").chmod(0o755)
            base_co_env = {
                "PATH": f"{fake_bin}:/usr/bin:/bin",
                "GITHUB_WORKSPACE": str(ws),
                "GITHUB_REPOSITORY": "AFK-surf/zan",
                "GITHUB_SHA": want_sha,
                "GH_TOKEN": "secret-tok",
                "FAKE_GIT_LOG": str(git_log),
                "FAKE_FETCH_HEAD": want_sha,
                "FAKE_HEAD": want_sha,
            }
            for event, ref, expect_first in (
                ("merge_group", "refs/heads/gh-readonly-queue/main/pr-1", "+refs/heads/gh-readonly-queue/main/pr-1:refs/remotes/origin/ci-head"),
                ("pull_request", "refs/pull/1/merge", "+refs/pull/1/merge:refs/remotes/origin/ci-head"),
                ("push", "refs/heads/main", want_sha),
                ("workflow_dispatch", "refs/heads/main", want_sha),
            ):
                git_log.write_text("")
                res = subprocess.run(
                    ["bash", "-euo", "pipefail", "-c", co_body],
                    env={**base_co_env, "ZAN_CO_EVENT": event, "GITHUB_REF": ref},
                    capture_output=True, text=True,
                )
                self.assertEqual(res.returncode, 0, f"{event}: {res.stderr}\n{res.stdout}")
                self.assertNotIn("secret-tok", git_log.read_text())
                fetch_lines = [ln for ln in git_log.read_text().splitlines() if "fetch " in ln]
                self.assertEqual(len(fetch_lines), 1, f"{event}: {fetch_lines}")
                self.assertIn(f"origin {expect_first}", fetch_lines[0])
                self.assertIn("CFG_COUNT=1 CFG_KEY=http.https://github.com/.extraheader CFG_VAL_SET=1 PROMPT=0", fetch_lines[0])
                non_fetch = [ln for ln in git_log.read_text().splitlines() if "fetch " not in ln]
                self.assertTrue(all("CFG_COUNT= " in ln for ln in non_fetch), non_fetch)

            # Wrong HEAD fails closed.
            res = subprocess.run(
                ["bash", "-euo", "pipefail", "-c", co_body],
                env={**base_co_env, "ZAN_CO_EVENT": "push", "GITHUB_REF": "refs/heads/main", "FAKE_HEAD": wrong_sha},
                capture_output=True, text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("Checkout HEAD", res.stderr)

            # Invalid GITHUB_SHA fails closed before invoking git.
            git_log.write_text("")
            res = subprocess.run(
                ["bash", "-euo", "pipefail", "-c", co_body],
                env={**base_co_env, "GITHUB_SHA": "not-a-sha", "ZAN_CO_EVENT": "push", "GITHUB_REF": "refs/heads/main"},
                capture_output=True, text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertEqual(git_log.read_text(), "")

    def test_verify_library_dir_checks_exact_set_and_marker(self):
        mac = gates.mac_candidate
        marker = b"ZAN_TEST_ACTION_TRACE_FILE"
        win_mod = gates.win_candidate
        with tempfile.TemporaryDirectory() as tmp:
            win = Path(tmp, "win")
            win.mkdir()
            (win / win_mod.REMOTE).write_bytes(marker)
            (win / win_mod.GPU).write_bytes(b"gpu")
            with patch.object(win_mod, "libraries", return_value=(win_mod.REMOTE, win_mod.GPU)):
                gates.verify_library_dir(win, "win32-x64", trace=True)
                with self.assertRaisesRegex(ValueError, "marker"):
                    gates.verify_library_dir(win, "win32-x64", trace=False)
                (win / "extra.dll").write_bytes(b"extra")
                with self.assertRaisesRegex(ValueError, "Wrong CI library"):
                    gates.verify_library_dir(win, "win32-x64", trace=True)

            mac_dir = Path(tmp, "mac")
            mac_dir.mkdir()
            with patch.object(mac, "libraries", return_value=(mac.REMOTE, mac.GPU)):
                (mac_dir / mac.REMOTE).write_bytes(marker)
                (mac_dir / mac.GPU).write_bytes(b"gpu")
                gates.verify_library_dir(mac_dir, "darwin-arm64", trace=True)
                (mac_dir / mac.GPU).write_bytes(marker)
                with self.assertRaisesRegex(ValueError, "marker"):
                    gates.verify_library_dir(mac_dir, "darwin-arm64", trace=True)

    def test_mac_candidate_prefers_apfs_clone_and_falls_back(self):
        mac = gates.mac_candidate
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp, "Chromium.app")
            src.mkdir()
            dst = Path(tmp, "copy.app")

            with patch.object(mac.sys, "platform", "darwin"), \
                    patch.object(mac.subprocess, "run", return_value=subprocess.CompletedProcess([], 0)) as run, \
                    patch.object(mac.shutil, "copytree") as copytree:
                mac.copy_app(src, dst)
                run.assert_called_once_with(["cp", "-cR", str(src), str(dst)], capture_output=True)
                copytree.assert_not_called()

            def partial_fail(*_args, **_kwargs):
                dst.mkdir()
                (dst / "partial").write_text("x")
                return subprocess.CompletedProcess([], 1)

            with patch.object(mac.sys, "platform", "darwin"), \
                    patch.object(mac.subprocess, "run", side_effect=partial_fail) as run, \
                    patch.object(mac.shutil, "copytree") as copytree:
                mac.copy_app(src, dst)
                run.assert_called_once()
                self.assertFalse(dst.exists())
                copytree.assert_called_once_with(src, dst, symlinks=True)

            with patch.object(mac.sys, "platform", "darwin"), \
                    patch.object(mac.subprocess, "run", side_effect=OSError("missing cp")), \
                    patch.object(mac.shutil, "copytree") as copytree:
                mac.copy_app(src, dst)
                copytree.assert_called_once_with(src, dst, symlinks=True)

            with patch.object(mac.sys, "platform", "linux"), \
                    patch.object(mac.subprocess, "run") as run, \
                    patch.object(mac.shutil, "copytree") as copytree:
                mac.copy_app(src, dst)
                run.assert_not_called()
                copytree.assert_called_once_with(src, dst, symlinks=True)

    def test_mac_candidate_swap_libraries_replaces_staged_bundle_only(self):
        mac = gates.mac_candidate
        with tempfile.TemporaryDirectory() as tmp:
            stage_root = Path(tmp, "stage")
            staged = stage_root / "zan-engine-abc" / "Chromium.app"
            exe = staged / "Contents/MacOS/Chromium"
            fw = staged / "Contents/Frameworks"
            exe.parent.mkdir(parents=True)
            fw.mkdir(parents=True)
            exe.write_bytes(b"exe")
            (fw / mac.REMOTE).write_bytes(b"old-remote")
            (fw / mac.GPU).write_bytes(b"old-gpu")
            src_dir = Path(tmp, "trace")
            src_dir.mkdir()
            (src_dir / mac.REMOTE).write_bytes(b"new-remote")
            (src_dir / mac.GPU).write_bytes(b"new-gpu")
            old_inode = (fw / mac.REMOTE).stat().st_ino
            with patch.object(mac.sys, "platform", "darwin"), \
                    patch.object(mac, "libraries", return_value=(mac.REMOTE, mac.GPU)), \
                    patch.dict("os.environ", {"ZAN_ENGINE_STAGE_ROOT": str(stage_root)}):
                self.assertIsNone(mac.swap_libraries(exe, src_dir / mac.REMOTE))
            self.assertEqual((fw / mac.REMOTE).read_bytes(), b"new-remote")
            self.assertEqual((fw / mac.GPU).read_bytes(), b"new-gpu")
            # Atomic replace avoids overwriting an executed Mach-O inode in place.
            self.assertNotEqual((fw / mac.REMOTE).stat().st_ino, old_inode)

            # Reject paths outside zan-engine-* staging or inside .engine cache.
            engine_app = Path(tmp, ".engine", "zan-engine-x", "Chromium.app")
            engine_exe = engine_app / "Contents/MacOS/Chromium"
            (engine_app / "Contents/Frameworks").mkdir(parents=True)
            engine_exe.parent.mkdir(parents=True)
            engine_exe.write_bytes(b"exe")
            with patch.object(mac.sys, "platform", "darwin"), \
                    patch.object(mac, "libraries", return_value=(mac.REMOTE, mac.GPU)):
                with self.assertRaisesRegex(RuntimeError, "staged macOS browser bundle"):
                    mac.swap_libraries(engine_exe, src_dir / mac.REMOTE)

            # Symlink destination is refused.
            (fw / mac.REMOTE).unlink()
            (fw / mac.REMOTE).symlink_to(src_dir / mac.REMOTE)
            with patch.object(mac.sys, "platform", "darwin"), \
                    patch.object(mac, "libraries", return_value=(mac.REMOTE, mac.GPU)), \
                    patch.dict("os.environ", {"ZAN_ENGINE_STAGE_ROOT": str(stage_root)}):
                with self.assertRaisesRegex(RuntimeError, "Invalid candidate destination"):
                    mac.swap_libraries(exe, src_dir / mac.REMOTE)

    def test_browser_tier_resolution_and_fail_closed_trace_id(self):
        workflows = Path(__file__).resolve().parents[1] / "workflows"
        ci = (workflows / "ci.yml").read_text()
        full_bd = (workflows / "browser-desktops.yml").read_text()
        desktop = full_bd.split("\n  desktop:\n", 1)[1].split("\n  soak:\n", 1)[0]

        # Exercise the exact Resolve browser tier step from ci.yml.
        tier_script = workflow_script(ci, "Resolve browser tier")
        with tempfile.TemporaryDirectory() as tmp:
            for event, inp, bfull, want in (
                ("merge_group", "full", "false", "smoke"),
                ("merge_group", "smoke", "true", "full"),
                ("pull_request", "full", "false", "smoke"),
                ("pull_request", "full", "true", "smoke"),
                ("push", "full", "false", "smoke"),
                ("push", "full", "true", "smoke"),
                ("schedule", "smoke", "false", "full"),
                ("workflow_dispatch", "", "false", "full"),
                ("workflow_dispatch", "full", "false", "full"),
                ("workflow_dispatch", "smoke", "true", "smoke"),
                ("workflow_dispatch", "invalid", "false", None),
            ):
                out = Path(tmp, f"tier-{event}-{inp}-{bfull}.out")
                res = subprocess.run(["bash", "-e", "-c", tier_script], capture_output=True, text=True,
                    env={"PATH": "/usr/bin:/bin", "EVENT_NAME": event, "INPUT_TIER": inp,
                         "BROWSER_FULL": bfull, "GITHUB_OUTPUT": str(out)})
                if want is None:
                    self.assertNotEqual(res.returncode, 0)
                else:
                    self.assertEqual(res.returncode, 0, res.stderr)
                    self.assertEqual(out.read_text(), f"tier={want}\n")

        # Exercise the exact Run browser suites step from browser-desktops.yml.
        suites_script = workflow_script(desktop, "Run browser suites")
        with tempfile.TemporaryDirectory() as tmp:
            calls_log = Path(tmp, "calls.log")
            stub = f'python() {{ printf "%s\\n" "$*" >> "{calls_log}"; }}\n'
            for platform, tier, trace, want in (
                ("darwin-arm64", "smoke", "12345",
                 "ui/scripts/real_browser/profiles.py --suite ci --tier smoke "
                 "--ui ui/out/libzan_remote.dylib --trace-ui ui/out/trace/libzan_remote.dylib"),
                ("darwin-arm64", "full", "12345",
                 "ui/scripts/real_browser/profiles.py --suite ci --tier full "
                 "--ui ui/out/libzan_remote.dylib --trace-ui ui/out/trace/libzan_remote.dylib"),
                ("win32-x64", "smoke", "12345",
                 "ui/scripts/real_browser/profiles.py --suite ci --tier smoke "
                 "--ui ui/out/libzan_remote.dylib --trace-ui ui/out/trace/libzan_remote.dylib"),
                ("win32-x64", "full", "12345",
                 "ui/scripts/real_browser/profiles.py --suite ci --tier full --ci-group profiles-trace "
                 "--ui ui/out/libzan_remote.dylib --trace-ui ui/out/trace/libzan_remote.dylib"),
                ("win32-x64", "smoke", "", None),
                ("win32-x64", "fast", "12345", None),
            ):
                calls_log.write_text("")
                res = subprocess.run(["bash", "-e", "-c", stub + suites_script], capture_output=True, text=True,
                    env={"PATH": "/usr/bin:/bin", "PLATFORM": platform, "CANDIDATE_FLAG": "--ui",
                         "CANDIDATE": "ui/out/libzan_remote.dylib", "BROWSER_TIER": tier, "TRACE_ID": trace})
                if want is None:
                    self.assertNotEqual(res.returncode, 0)
                    self.assertEqual(calls_log.read_text(), "")
                else:
                    self.assertEqual(res.returncode, 0, res.stderr)
                    self.assertEqual(calls_log.read_text().strip(), want)

    def test_verify_artifact_prefetch_empty_trace_args_bash32_safe(self):
        def strip_shell_comments(script):
            out = []
            for line in script.splitlines():
                in_single = False
                in_double = False
                escaped = False
                cut = len(line)
                for idx, ch in enumerate(line):
                    if escaped:
                        escaped = False
                        continue
                    if ch == "\\" and not in_single:
                        escaped = True
                        continue
                    if ch == "'" and not in_double:
                        in_single = not in_single
                    elif ch == '"' and not in_single:
                        in_double = not in_double
                    elif ch == "#" and not in_single and not in_double:
                        if idx == 0 or line[idx - 1] in " \t":
                            cut = idx
                            break
                out.append(line[:cut])
            return "\n".join(out)

        def assert_bash32_guarded_array(script, name, ctx):
            code = strip_shell_comments(script)
            guarded = r'(?<!")' + re.escape(f'${{{name}[@]+"${{{name}[@]}}"}}') + r'(?!")'
            self.assertGreaterEqual(
                len(re.findall(guarded, code)),
                1,
                f"{ctx}: expected Bash 3.2 guarded ${{{name}[@]+\"${{{name}[@]}}\"}}",
            )
            remainder = re.sub(guarded, "", code)
            self.assertNotRegex(
                remainder,
                rf"\$\{{{name}\[@\]",
                f"{ctx}: unguarded ${{{name}[@]}} fails on macOS Bash 3.2 under set -u or breaks word splitting",
            )

        workflow = (Path(__file__).resolve().parents[1] / "workflows/browser-desktops.yml").read_text()
        desktop, soak = workflow.split("\n  desktop:\n", 1)[1].split("\n  soak:\n", 1)
        soak = soak.split("\n  budget:\n", 1)[0]

        with tempfile.TemporaryDirectory() as tmp:
            # 1) Checkout repository `targets` loop in desktop job.
            checkout_script = workflow_script(desktop, "Checkout repository")
            assert_bash32_guarded_array(checkout_script, "targets", "desktop/Checkout repository")

            for_lines = [
                line.strip()
                for line in strip_shell_comments(checkout_script).splitlines()
                if re.search(r"\bfor\s+tgt\s+in\b", line)
            ]
            self.assertEqual(len(for_lines), 1, f"expected 1 targets loop, got {for_lines}")
            loop_header = for_lines[0]
            loop_out = Path(tmp, "targets_loop.bin")
            for label, init_expr, want_items in (
                ("empty", "targets=()", []),
                ("with_spaces", 'targets=("first with space" "second with space")', [b"first with space", b"second with space"]),
            ):
                with self.subTest(site="checkout_targets_loop", case=label):
                    loop_out.write_bytes(b"")
                    snippet = (
                        "set -euo pipefail\n"
                        f"{init_expr}\n"
                        f"{loop_header}\n"
                        f'  printf "%s\\0" "$tgt" >> "{loop_out}"\n'
                        "done\n"
                    )
                    res = subprocess.run(["bash", "-e", "-c", snippet], capture_output=True, text=True)
                    self.assertEqual(res.returncode, 0, res.stderr)
                    raw = loop_out.read_bytes()
                    got = raw.split(b"\0")[:-1] if raw else []
                    self.assertEqual(got, want_items)

            # Full Checkout repository step with space-containing GITHUB_REF.
            fetch_log = Path(tmp, "git_fetch.bin")
            sha = "0123456789abcdef0123456789abcdef01234567"
            git_stub = (
                "git() {\n"
                '  local args=("$@")\n'
                '  local i=0\n'
                '  while (( i < ${#args[@]} )); do\n'
                '    case "${args[$i]}" in\n'
                '      -C|-c) i=$((i + 2)) ;;\n'
                '      *) break ;;\n'
                '    esac\n'
                '  done\n'
                '  case "${args[$i]:-}" in\n'
                '    remote) return 0 ;;\n'
                '    fetch) printf "%s\\0" "${args[${#args[@]}-1]}" >> "' + str(fetch_log) + '" ;;\n'
                '    rev-parse) printf "%s\\n" "' + sha + '" ;;\n'
                '  esac\n'
                "}\n"
            )
            fetch_log.write_bytes(b"")
            res = subprocess.run(
                ["bash", "-e", "-c", git_stub + checkout_script],
                capture_output=True,
                text=True,
                env={
                    "PATH": "/usr/bin:/bin",
                    "GITHUB_WORKSPACE": tmp,
                    "GITHUB_SHA": sha,
                    "GITHUB_REF": "refs/pull/42 with space/merge",
                    "ZAN_CO_EVENT": "pull_request",
                    "GITHUB_REPOSITORY": "AFK-surf/zan",
                    "GH_TOKEN": "tok",
                },
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                fetch_log.read_bytes().split(b"\0")[:-1],
                [b"+refs/pull/42 with space/merge:refs/remotes/origin/ci-head"],
            )

            # 2) Verify artifact `trace_args` in both desktop and soak jobs.
            step_name = "Verify artifact ${{ inputs.artifact_id }} sha256:${{ inputs.digest }}"
            argv_file = Path(tmp, "argv.bin")
            py_stub = f'python() {{ printf "%s\\0" "$@" > "{argv_file}"; }}\n'
            for job_name, body in (("desktop", desktop), ("soak", soak)):
                script = workflow_script(body, step_name)
                assert_bash32_guarded_array(script, "trace_args", f"{job_name}/Verify artifact")

                for trace_id, trace_digest, want_tail in (
                    ("", "", []),
                    ("32", "cafebabe", ["32", "cafebabe"]),
                    ("32 with space", "digest with space", ["32 with space", "digest with space"]),
                ):
                    with self.subTest(job=job_name, trace_id=trace_id):
                        argv_file.write_bytes(b"")
                        res = subprocess.run(
                            ["bash", "-e", "-c", py_stub + script],
                            capture_output=True,
                            text=True,
                            env={
                                "PATH": "/usr/bin:/bin",
                                "RUNNER_OS": "macOS",
                                "ZAN_VERSION": "",
                                "SUITES": "profiles" if not trace_id else "all",
                                "PLATFORM": "darwin-arm64",
                                "ART_ID": "31",
                                "DIGEST": "deadbeef",
                                "TRACE_ID": trace_id,
                                "TRACE_DIGEST": trace_digest,
                            },
                        )
                        self.assertEqual(res.returncode, 0, res.stderr)
                        got = argv_file.read_bytes().split(b"\0")[:-1]
                        want = [
                            s.encode()
                            for s in (
                                ".github/scripts/browser_desktops.py",
                                "prefetch",
                                "darwin-arm64",
                                "31",
                                "deadbeef",
                                *want_tail,
                            )
                        ]
                        self.assertEqual(got, want)

    def test_native_ui_build_only_fails_closed_outside_workflow_dispatch(self):
        if os.name == "nt":
            return
        verify_script = Path(__file__).resolve().parents[2] / "ui/scripts/verify-native-ui.sh"
        for bad_env in (
            {"ZAN_NATIVE_UI_BUILD_ONLY": "2", "GITHUB_EVENT_NAME": "workflow_dispatch"},
            {"ZAN_NATIVE_UI_BUILD_ONLY": "1", "GITHUB_EVENT_NAME": "pull_request"},
            {"ZAN_NATIVE_UI_BUILD_ONLY": "1", "GITHUB_EVENT_NAME": "merge_group"},
            {"ZAN_NATIVE_UI_BUILD_ONLY": "1", "GITHUB_EVENT_NAME": "push"},
            {"ZAN_NATIVE_UI_BUILD_ONLY": "1", "GITHUB_EVENT_NAME": "schedule"},
            {"ZAN_NATIVE_UI_BUILD_ONLY": "1"},
        ):
            with self.subTest(env=bad_env):
                env = {k: v for k, v in os.environ.items() if k not in ("GITHUB_EVENT_NAME", "ZAN_NATIVE_UI_BUILD_ONLY")}
                env.update(bad_env)
                res = subprocess.run(["bash", str(verify_script), "--macos-only"], capture_output=True, text=True, env=env)
                self.assertEqual(res.returncode, 1, (res.stdout, res.stderr))
                self.assertIn("ERROR: ZAN_NATIVE_UI_BUILD_ONLY=", res.stderr)


    def test_win_full_split_phase_union_and_disjoint(self):
        import importlib
        import types

        real_browser_dir = str(Path(__file__).resolve().parents[2] / "ui/scripts/real_browser")
        if real_browser_dir not in sys.path:
            sys.path.insert(0, real_browser_dir)
        stub_mods = {
            name: types.ModuleType(name)
            for name in ("websocket", "psutil")
            if name not in sys.modules
        }
        with patch.dict(sys.modules, stub_mods):
            rb_profiles = importlib.import_module("profiles")

        g_pt = set(rb_profiles.CI_PHASE_GROUPS["profiles-trace"])
        g_sl = set(rb_profiles.CI_PHASE_GROUPS["sidebar-layout"])
        full_set = set(rb_profiles.CI_FULL_PHASES)
        self.assertEqual(g_pt | g_sl, full_set, "Split groups must cover 100% of full CI phases")
        self.assertEqual(g_pt & g_sl, set(), "Split groups must be pairwise disjoint")

        # Execute run_ci_suites with lightweight stubs to confirm runtime phase/case coverage parity.
        def run_with_group(group, trace_lib):
            called = []

            def fake_profiles(browser, override, *, include_multiselect=False, include_e2e=False, smoke=False):
                tag = "trace" if rb_profiles.TRACE.enabled else f"profiles(ms={include_multiselect},e2e={include_e2e},smoke={smoke})"
                called.append(tag)
                rb_profiles._EXECUTED_CASES.append(tag)

            def fake_sidebar(browser, override):
                called.append("sidebar")
                rb_profiles._EXECUTED_CASES.append("sidebar")

            def fake_layout(browser, override):
                called.append("layout")
                rb_profiles._EXECUTED_CASES.append("layout")

            with patch.object(rb_profiles, "check_profiles", side_effect=fake_profiles), \
                    patch.object(rb_profiles, "check_sidebar_actions", side_effect=fake_sidebar), \
                    patch.object(rb_profiles, "layout_cases", side_effect=fake_layout), \
                    patch.object(rb_profiles.mac_candidate, "swap_libraries", return_value="trace-ov"), \
                    patch.object(rb_profiles.win_candidate, "swap_libraries", return_value="trace-ov"), \
                    redirect_stdout(io.StringIO()):
                rb_profiles.run_ci_suites("browser", "ov", trace_lib, tier="full", phase_group=group)
            return called

        all_calls = run_with_group("all", Path("trace.dll"))
        pt_calls = run_with_group("profiles-trace", Path("trace.dll"))
        sl_calls = run_with_group("sidebar-layout", None)
        self.assertEqual(set(pt_calls) | set(sl_calls), set(all_calls))
        self.assertEqual(set(pt_calls) & set(sl_calls), set())
        self.assertEqual(len(pt_calls) + len(sl_calls), len(all_calls))

        # Fail-closed guardrails on invalid group/tier/trace combinations.
        with self.assertRaisesRegex(RuntimeError, "requires --tier full"):
            rb_profiles.run_ci_suites("browser", "ov", Path("trace.dll"), tier="smoke", phase_group="profiles-trace")
        with self.assertRaisesRegex(RuntimeError, "requires --trace-ui"):
            rb_profiles.run_ci_suites("browser", "ov", None, tier="full", phase_group="profiles-trace")
        with self.assertRaisesRegex(RuntimeError, "does not accept --trace-ui"):
            rb_profiles.run_ci_suites("browser", "ov", Path("trace.dll"), tier="full", phase_group="sidebar-layout")

        # Exercise the exact desktop-layout job script in browser-desktops.yml.
        workflow = (Path(__file__).resolve().parents[1] / "workflows/browser-desktops.yml").read_text()
        layout_job = workflow.split("\n  desktop-layout:\n", 1)[1].split("\n  desktop-gate:\n", 1)[0]
        layout_script = workflow_script(layout_job, "Run browser suites (sidebar + layout)")
        with tempfile.TemporaryDirectory() as tmp:
            calls_log = Path(tmp, "calls.log")
            stub = f'python() {{ printf "%s\\n" "$*" >> "{calls_log}"; }}\n'
            res = subprocess.run(
                ["bash", "-e", "-c", stub + layout_script],
                capture_output=True, text=True,
                env={"PATH": "/usr/bin:/bin", "CANDIDATE_FLAG": "--ui",
                     "CANDIDATE": "ui/out/zan_remote.dll", "BROWSER_TIER": "full"},
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                calls_log.read_text().strip(),
                "ui/scripts/real_browser/profiles.py --suite ci --tier full --ci-group sidebar-layout "
                "--ui ui/out/zan_remote.dll",
            )
            calls_log.write_text("")
            bad = subprocess.run(
                ["bash", "-e", "-c", stub + layout_script],
                capture_output=True, text=True,
                env={"PATH": "/usr/bin:/bin", "CANDIDATE_FLAG": "--ui",
                     "CANDIDATE": "ui/out/zan_remote.dll", "BROWSER_TIER": "smoke"},
            )
            self.assertNotEqual(bad.returncode, 0)
            self.assertEqual(calls_log.read_text(), "")

        # Verify fail-closed desktop-gate judgement across all run modes and result matrices.
        all_results = ("success", "failure", "cancelled", "skipped")
        mode_expectations = (
            ("win-ci-full", ("win32-x64", "", "1", "all", "full", False), ("success", "success")),
            ("win-ci-smoke", ("win32-x64", "", "1", "all", "smoke", False), ("success", "skipped")),
            ("mac-ci-full", ("darwin-arm64", "", "1", "all", "full", False), ("success", "skipped")),
            ("mac-ci-smoke", ("darwin-arm64", "", "1", "all", "smoke", False), ("success", "skipped")),
            ("win-release", ("win32-x64", "0.6.5", "1", "all", "full", False), ("success", "skipped")),
            ("win-soak-repeats", ("win32-x64", "", "3", "all", "full", False), ("skipped", "skipped")),
            ("win-soak-suites", ("win32-x64", "", "1", "profiles", "full", False), ("skipped", "skipped")),
            ("win-sync-five-scopes", ("win32-x64", "", "1", "all", "full", True), ("skipped", "skipped")),
        )
        for mode_label, cfg, want_pair in mode_expectations:
            for d_res in all_results:
                for l_res in all_results:
                    ok, errs = gates.judge_desktop_split(*cfg, d_res, l_res)
                    want_ok = (d_res, l_res) == want_pair
                    self.assertEqual(
                        ok, want_ok,
                        f"{mode_label} ({d_res}, {l_res}): got ok={ok} errs={errs}, want {want_ok}",
                    )
                    if not want_ok:
                        self.assertTrue(errs)

        # Also exercise the exact CLI entrypoint used by desktop-gate in browser-desktops.yml.
        gate_script = Path(__file__).resolve().parent / "browser_desktops.py"
        for env_extra, want_rc in (
            ({"PLATFORM": "win32-x64", "ZAN_VERSION": "", "REPEATS": "1", "SUITES": "all",
              "BROWSER_TIER": "full", "SYNC_FIVE_SCOPES": "false",
              "DESKTOP_RESULT": "success", "DESKTOP_LAYOUT_RESULT": "success"}, 0),
            ({"PLATFORM": "win32-x64", "ZAN_VERSION": "", "REPEATS": "1", "SUITES": "all",
              "BROWSER_TIER": "full", "SYNC_FIVE_SCOPES": "false",
              "DESKTOP_RESULT": "success", "DESKTOP_LAYOUT_RESULT": "skipped"}, 1),
            ({"PLATFORM": "win32-x64", "ZAN_VERSION": "", "REPEATS": "1", "SUITES": "all",
              "BROWSER_TIER": "smoke", "SYNC_FIVE_SCOPES": "false",
              "DESKTOP_RESULT": "success", "DESKTOP_LAYOUT_RESULT": "skipped"}, 0),
        ):
            proc = subprocess.run(
                [sys.executable, "-I", "-B", str(gate_script), "check-split"],
                capture_output=True, text=True, env={"PATH": "/usr/bin:/bin", **env_extra},
            )
            self.assertEqual(proc.returncode, want_rc, (env_extra, proc.stdout, proc.stderr))


if __name__ == "__main__":
    unittest.main(verbosity=2)
