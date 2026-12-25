"""Offline job, artifact and workflow fixtures. No Actions calls or release builds."""
from contextlib import redirect_stderr, redirect_stdout
from datetime import datetime, timezone
import hashlib
import io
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
                     [dict(row, name=row["name"][:-1]+"1")], [dict(row, id=32)],
                     [dict(row, digest="")], [dict(row, digest="sha256:" + "9"*64)]):
            with self.assertRaises(ValueError):
                select(rows)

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
            calls = []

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

            def fake_open(*_args, **_kwargs):
                calls.append(1)
                if len(calls) == 1:
                    return PartialStream(b"corrupt-partial-zip-1", TimeoutError("read tcp timed out"))
                if len(calls) == 2:
                    return PartialStream(b"corrupt-partial-zip-2", urllib.error.URLError("tls handshake timeout"))
                return io.BytesIO(good_bytes)

            sleeps = []
            dest = Path(tmp, "out")
            err = io.StringIO()
            with patch.object(gates, "_open_url", side_effect=fake_open), \
                    patch.object(gates.time, "sleep", side_effect=sleeps.append), \
                    redirect_stderr(err):
                gates.download(row, dest)
            self.assertEqual(len(calls), 3)
            self.assertEqual(sleeps, [2, 5])
            self.assertEqual((dest / "good.dll").read_text(), "fixture")
            log = err.getvalue()
            self.assertIn("attempt 1/3 failed: read tcp timed out; retrying in 2s", log)
            self.assertIn("attempt 2/3 failed: tls handshake timeout; retrying in 5s", log)

    def test_download_fails_after_exhausting_retries(self):
        row, _ = fixture("win32-x64")
        with tempfile.TemporaryDirectory() as tmp:
            calls = []

            def fake_open(*_args, **_kwargs):
                calls.append(1)
                raise urllib.error.HTTPError(
                    "https://api.github.com/repos/x/y/actions/artifacts/31/zip",
                    502,
                    "Bad Gateway",
                    None,
                    io.BytesIO(b"upstream reset"),
                )

            sleeps = []
            dest = Path(tmp, "out")
            err = io.StringIO()
            with patch.object(gates, "_open_url", side_effect=fake_open), \
                    patch.object(gates.time, "sleep", side_effect=sleeps.append), \
                    redirect_stderr(err), \
                    self.assertRaises(urllib.error.HTTPError):
                gates.download(row, dest)
            self.assertEqual(len(calls), 3)
            self.assertEqual(sleeps, [2, 5])
            self.assertFalse(dest.exists())
            log = err.getvalue()
            self.assertIn("attempt 1/3 failed: HTTP 502 Bad Gateway: upstream reset; retrying in 2s", log)
            self.assertIn("attempt 2/3 failed: HTTP 502 Bad Gateway: upstream reset; retrying in 5s", log)
            self.assertIn("attempt 3/3 failed: HTTP 502 Bad Gateway: upstream reset", log)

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

    def test_ci_library_marker_before_extraction(self):
        row, _ = fixture("win32-x64")
        win = gates.win_candidate
        # The fixture is the single library of a host before 0.5.26, whatever the checked-in manifest says.
        with tempfile.TemporaryDirectory() as tmp, patch.object(win, "libraries", return_value=(win.LOCAL,)):
            archive = Path(tmp, "fixture.zip")
            for trace in (False, True):
                with zipfile.ZipFile(archive, "w") as z:
                    z.writestr("zan_invar_shell.dll", b"ZAN_TEST_ACTION_TRACE_FILE" if trace else b"production")
                data = archive.read_bytes()
                row["digest"] = "sha256:" + hashlib.sha256(data).hexdigest()
                with patch.object(gates, "_open_url", side_effect=lambda *_a, **_k: io.BytesIO(data)):
                    dest = Path(tmp, str(trace))
                    with self.assertRaisesRegex(ValueError, "marker"):
                        gates.download(row, dest, "win32-x64", trace=not trace)
                    with self.assertRaisesRegex(ValueError, "Wrong CI library"):
                        gates.download(row, dest, "darwin-arm64", trace=trace)
                    self.assertFalse(dest.exists())
                    gates.download(row, dest, "win32-x64", trace=trace)

    def test_win_remote_artifacts_require_all_three_and_only_ui_can_trace(self):
        row, _ = fixture("win32-x64")
        win = gates.win_candidate
        marker = b"ZAN_TEST_ACTION_TRACE_FILE"
        three = (win.REMOTE, win.GPU, win.LOCAL)
        with tempfile.TemporaryDirectory() as tmp, patch.object(win, "libraries", return_value=three):
            archive = Path(tmp, "three.zip")
            for files, trace, error in [
                ({win.REMOTE: marker, win.GPU: b"gpu"}, True, "Wrong CI library"),
                ({win.LOCAL: b"shell"}, False, "Wrong CI library"),
                ({win.REMOTE: marker, win.GPU: marker, win.LOCAL: b"shell"}, True, "marker"),
                ({win.REMOTE: marker, win.GPU: b"gpu", win.LOCAL: marker}, True, "marker"),
                ({win.REMOTE: marker, win.GPU: b"gpu", win.LOCAL: b"shell"}, False, "marker"),
                ({win.REMOTE: marker, win.GPU: b"gpu", win.LOCAL: b"shell"}, True, None),
                ({win.REMOTE: b"ui", win.GPU: b"gpu", win.LOCAL: b"shell"}, False, None),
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
                        (dest / win.LOCAL).unlink()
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

    def test_windows_crashpad_capture_covers_ci_and_release_runs(self):
        desktop = (Path(__file__).resolve().parents[1] / "workflows/browser-desktops.yml").read_text()
        self.assertIn("ZAN_CAPTURE_CRASHPAD: ${{ inputs.platform == 'win32-x64' }}\n", desktop)
        for name in ("Summarize Windows browser crashes", "Upload Windows browser crashes"):
            with self.subTest(step=name):
                step = desktop.split(f"- name: {name}\n", 1)[1].split("\n", 1)[0]
                self.assertEqual(step.strip(), "if: failure() && runner.os == 'Windows'")
        defender = desktop.split("- name: Turn off Defender real-time scan\n", 1)[1].split("\n", 1)[0]
        self.assertEqual(defender.strip(), "if: runner.os == 'Windows' && inputs.version == ''")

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

    def test_ci_and_release_share_only_the_tested_artifact(self):
        workflows = Path(__file__).resolve().parents[1] / "workflows"
        full = (workflows / "browser-desktops.yml").read_text()
        desktop = full.split("\n  desktop:\n", 1)[1].split("\n  soak:\n", 1)[0]
        soak = full.split("\n  soak:\n", 1)[1].split("\n  budget:\n", 1)[0]
        budget = full.split("\n  budget:\n", 1)[1]
        self.assertIn('printf \'ZAN_GIT_BASH=%s\\n\' "$ZAN_GIT_BASH" >> "$GITHUB_OUTPUT"', desktop)
        self.assertIn('ZAN_GIT_BASH: ${{ steps.verify_artifact.outputs.ZAN_GIT_BASH }}', desktop)
        self.assertIn("if: inputs.repeats == '1' && inputs.suites == 'all'\n", desktop)
        self.assertIn("timeout-minutes: 8\n", desktop)
        self.assertNotIn("strategy:", desktop)
        self.assertNotIn("matrix:", desktop)
        self.assertIn('profiles.py --suite ci --tier "${BROWSER_TIER}" --ui "${CANDIDATE:?}" --trace-ui "ui/out/trace/${CANDIDATE##*/}"', desktop)
        self.assertIn('profiles.py --suite profiles "$CANDIDATE_FLAG" "$CANDIDATE"', desktop)
        self.assertIn('profiles.py --suite layout "$CANDIDATE_FLAG" "$CANDIDATE"', desktop)
        self.assertIn("Clean staged browser app", desktop)
        self.assertIn("if: always() && inputs.version == ''\n", desktop)
        sidebar = desktop.split("- name: Run sidebar", 1)[1].split("- name: Run layout", 1)[0]
        self.assertIn("if: success() && inputs.version != '' && steps.suite.outcome == 'success'", sidebar)
        self.assertIn("timeout-minutes: 2", sidebar)
        self.assertIn('profiles.py --suite sidebar --exe "${CANDIDATE:?}"', sidebar)
        self.assertEqual(desktop.count("uses: ./.github/actions/real-browser"), 1)
        gate = "if: inputs.version == '' && inputs.trace_id != ''"
        self.assertEqual(desktop.count(gate), 1)
        self.assertIn("Run browser suites\n        id: suites\n        if: inputs.version == ''\n        timeout-minutes: 5", desktop)
        self.assertLess(desktop.index("Prepare browser"), desktop.index("Verify trace "))
        self.assertLess(desktop.index("Verify trace "), desktop.index("Run browser suites"))
        self.assertLess(desktop.index("Run browser suites"), desktop.index("Clean staged browser app"))
        self.assertLess(desktop.index("Run profiles"), desktop.index("Run sidebar"))
        self.assertLess(desktop.index("Run sidebar"), desktop.index("Run layout"))
        self.assertNotIn("ZAN_REQUIRE_ACTION_TRACE: '1'", desktop)
        # Never use actions/cache@v4 (which saves on PRs/merge_group); restore always, save on main only.
        for body_name, body in (("desktop", desktop), ("soak", soak)):
            self.assertNotIn("actions/cache@v", body, body_name)
            self.assertEqual(body.count("uses: actions/cache/restore@v4"), 1, body_name)
            self.assertEqual(body.count("uses: actions/cache/save@v4"), 1, body_name)
            save_block = body.split("- name: Save preinstalled pip site-packages (main only)", 1)[1].split("\n      - ", 1)[0]
            self.assertIn("github.ref == 'refs/heads/main'", save_block)
            self.assertIn("steps.pip_cache.outputs.cache-hit != 'true'", save_block)
            self.assertIn("steps.verify_artifact.outputs.save_pip_site == '1'", save_block)
            self.assertIn("key: zan-browser-site-v1-${{ runner.os }}-${{ runner.arch }}-py312-${{ hashFiles('ui/scripts/real_browser/requirements.txt') }}", body)
        # Soak job uses a dedicated non-matrix job with its own real-browser preparation and trace gate.
        self.assertNotIn("strategy:", soak)
        self.assertEqual(soak.count("uses: ./.github/actions/real-browser"), 1)
        self.assertEqual(soak.count("ZAN_REQUIRE_ACTION_TRACE: '1'"), 1)
        self.assertIn("    name: Wall clock\n", budget)
        self.assertIn("    if: always() && (inputs.version != '' || inputs.repeats != '1' || inputs.suites != 'all')\n", budget)
        self.assertIn("      - name: Check both desktops\n", budget)
        self.assertIn("needs: [desktop, soak]", budget)
        self.assertIn("browser_desktops.py check", budget)
        for source, jobs in (("ci", ("native-ui", "native-ui-win")), ("release", ("macos-arm64", "windows-x64"))):
            text = (workflows / f"{source}.yml").read_text()
            self.assertEqual(text.count("uses: ./.github/workflows/browser-desktops.yml"), 2)
            self.assertEqual(text.count("id: candidate\n"), 2)
            for platform, job in zip(("darwin-arm64", "win32-x64"), jobs):
                if source == "ci":
                    self.assertIn("trace_id: ${{ needs."+job+".outputs.trace_id }}", text)
                    self.assertIn("trace_digest: ${{ needs."+job+".outputs.trace_digest }}", text)
                    self.assertEqual(text.count(f"name: zan-trace-{platform}-attempt-"+"${{ github.run_attempt }}"), 1)
                else:
                    self.assertNotIn("trace_id:", text)
                kind = "release" if source == "release" else "browser"
                self.assertEqual(text.count(f"name: zan-{kind}-{platform}-attempt-"+"${{ github.run_attempt }}"), 1)
                self.assertIn(f"name: Browser {platform}\n", text)
                self.assertIn("artifact_id: ${{ needs."+job+".outputs.artifact_id }}", text)
                self.assertIn("digest: ${{ needs."+job+".outputs.digest }}", text)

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
        desktop = full_bd.split("\n  desktop:\n", 1)[1].split("\n  soak:\n", 1)[0]
        soak = full_bd.split("\n  soak:\n", 1)[1].split("\n  budget:\n", 1)[0]
        budget = full_bd.split("\n  budget:\n", 1)[1]
        release = (workflows / "release.yml").read_text()

        # ci.yml exposes all 1..8 options and forwards resolved outputs to both browser jobs.
        for n in range(1, 9):
            self.assertIn(f"          - '{n}'\n", ci)
        for snippet in (
            "browser_repeats:",
            "browser_suites:",
            "browser_repeats: ${{ steps.soak.outputs.repeats }}",
            "browser_suites: ${{ steps.soak.outputs.suites }}",
            "browser_tier: ${{ steps.browser_tier.outputs.tier }}",
            "repeats: ${{ needs.changes.outputs.browser_repeats }}",
            "suites: ${{ needs.changes.outputs.browser_suites }}",
            "tier: ${{ needs.changes.outputs.browser_tier }}",
        ):
            self.assertIn(snippet, ci)
        self.assertEqual(ci.count("repeats: ${{ needs.changes.outputs.browser_repeats }}"), 2)
        self.assertEqual(ci.count("suites: ${{ needs.changes.outputs.browser_suites }}"), 2)
        self.assertEqual(ci.count("tier: ${{ needs.changes.outputs.browser_tier }}"), 2)

        # browser-desktops.yml folds desktop into a single 8m job and isolates soak in its own 25m job.
        for snippet in (
            "      repeats:\n        type: string\n        default: '1'\n",
            "      suites:\n        type: string\n        default: 'all'\n",
            "      tier:\n        type: string\n        default: 'full'\n",
        ):
            self.assertIn(snippet, full_bd)
        self.assertIn("    if: inputs.repeats == '1' && inputs.suites == 'all'\n", desktop)
        self.assertIn("    runs-on: ${{ inputs.platform == 'win32-x64' && 'windows-2022' || 'macos-15' }}\n", desktop)
        self.assertIn("    timeout-minutes: 8\n", desktop)
        self.assertIn('      ZAN_DISABLE_CRASH_UPLOAD: "1"\n', desktop)
        self.assertIn("          name: browser-crashes-win32-x64-desktop-${{ github.run_attempt }}\n", desktop)

        self.assertIn("    if: inputs.version == '' && (inputs.repeats != '1' || inputs.suites != 'all')\n", soak)
        self.assertIn("    runs-on: ${{ inputs.platform == 'win32-x64' && 'windows-2022' || 'macos-15' }}\n", soak)
        self.assertIn("    timeout-minutes: 25\n", soak)
        self.assertIn('      ZAN_DISABLE_CRASH_UPLOAD: "1"\n', soak)
        self.assertIn("          name: browser-crashes-win32-x64-soak-${{ github.run_attempt }}\n", soak)
        self.assertIn("          SOAK_REPEATS: ${{ inputs.repeats }}\n", budget)
        self.assertIn("          SOAK_SUITES: ${{ inputs.suites }}\n", budget)
        self.assertNotIn("repeats:", release)
        self.assertNotIn("suites:", release)
        self.assertNotIn("tier:", release)

        # Execute the exact soak resolver script from ci.yml against all events and edge inputs.
        soak_step = ci.split("- name: Resolve browser soak inputs\n", 1)[1].split("run: |\n", 1)[1]
        soak_lines = []
        for line in soak_step.splitlines():
            if line and not line.startswith("          "):
                break
            soak_lines.append(line[10:] if len(line) >= 10 else "")
        soak_script = "\n".join(soak_lines) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            for event in ("pull_request", "push", "merge_group", "schedule"):
                out = Path(tmp, f"{event}.out")
                res = subprocess.run(
                    ["bash", "-e", "-c", soak_script],
                    env={"PATH": "/usr/bin:/bin", "EVENT_NAME": event, "INPUT_REPEATS": "8",
                         "INPUT_SUITES": "profiles", "GITHUB_OUTPUT": str(out)},
                    capture_output=True, text=True,
                )
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(out.read_text(), "repeats=1\nsuites=all\n")

            for inp_r, inp_s, want_r, want_s in (
                ("", "", "1", "all"),
                ("1", "all", "1", "all"),
                ("3", "profiles", "3", "profiles"),
                ("8", "profiles", "8", "profiles"),
                ("4", "all", "4", "all"),
            ):
                out = Path(tmp, f"ok-{inp_r}-{inp_s}.out")
                res = subprocess.run(
                    ["bash", "-e", "-c", soak_script],
                    env={"PATH": "/usr/bin:/bin", "EVENT_NAME": "workflow_dispatch", "INPUT_REPEATS": inp_r,
                         "INPUT_SUITES": inp_s, "GITHUB_OUTPUT": str(out)},
                    capture_output=True, text=True,
                )
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(out.read_text(), f"repeats={want_r}\nsuites={want_s}\n")

            for bad_r, bad_s in (("0", "all"), ("9", "all"), ("abc", "all"), ("1", "layout"), ("8", "invalid")):
                out = Path(tmp, f"bad-{bad_r}-{bad_s}.out")
                res = subprocess.run(
                    ["bash", "-e", "-c", soak_script],
                    env={"PATH": "/usr/bin:/bin", "EVENT_NAME": "workflow_dispatch", "INPUT_REPEATS": bad_r,
                         "INPUT_SUITES": bad_s, "GITHUB_OUTPUT": str(out)},
                    capture_output=True, text=True,
                )
                self.assertNotEqual(res.returncode, 0, f"Expected failure for repeats={bad_r!r} suites={bad_s!r}")

        # Execute the exact Run profiles loop script from soak job with a stub python.
        run_step = soak.split("- name: Run profiles\n", 1)[1].split("run: |\n", 1)[1]
        run_lines = []
        for line in run_step.splitlines():
            if line and not line.startswith("          "):
                break
            run_lines.append(line[10:] if len(line) >= 10 else "")
        run_script = "\n".join(run_lines) + "\n"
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
        self.assertNotIn("ensure-win-unzip.sh", action)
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
        soak = full.split("\n  soak:\n", 1)[1].split("\n  budget:\n", 1)[0]
        for body in (desktop, soak):
            self.assertIn('browser_desktops.py prefetch "$PLATFORM" "$ART_ID" "$DIGEST" "${trace_args[@]}"', body)
            self.assertIn("PIP_CACHE_HIT: ${{ steps.pip_cache.outputs.cache-hit }}", body)
            self.assertIn("PIP_SITE_DIR: ${{ runner.temp }}/zan-browser-site", body)
        self.assertIn("TRACE_ID: ${{ inputs.version == '' && inputs.trace_id || '' }}", desktop)
        self.assertIn("TRACE_ID: ${{ inputs.suites == 'all' && inputs.trace_id || '' }}", soak)

        # Exercise browser_desktops.prefetch() timing, trace receipt, single records() fetch, and pip site-packages modes.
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
                if log is not None:
                    log.write(f"[timing] download {row['name']} total=1ms\n")
                    log.flush()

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
            buf = io.StringIO()
            with patch.dict("os.environ", {**base_env, "GITHUB_REF": "refs/heads/main", "PIP_CACHE_HIT": "false"}), \
                    patch.object(gates, "records", side_effect=fake_records), \
                    patch.object(gates, "download", side_effect=fake_download), \
                    patch.object(gates, "_site_pth_path", return_value=pth_path), \
                    patch.object(gates.subprocess, "run", side_effect=fake_run), \
                    redirect_stdout(buf):
                gates.prefetch("darwin-arm64", "31", "b" * 64, "32", "a" * 64)
            text = buf.getvalue()
            for name in ("artifact", "pip", "sync", "trace"):
                self.assertIn(f"::group::prefetch {name} (exit 0, start=+", text)
                self.assertIn(f"{name}=", text)
            self.assertIn("[timing] prefetch total=", text)
            self.assertIn("records_ms=", text)
            self.assertIn("pip_mode=site-build", text)
            self.assertIn("[timing] download zan-browser-darwin-arm64-attempt-2 total=1ms", text)
            self.assertIn("[timing] download zan-trace-darwin-arm64-attempt-2 total=1ms", text)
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
            hit_buf = io.StringIO()
            with patch.dict("os.environ", {**base_env, "GITHUB_REF": "refs/heads/main", "PIP_CACHE_HIT": "true"}), \
                    patch.object(gates, "records", side_effect=fake_records), \
                    patch.object(gates, "download", side_effect=fake_download), \
                    patch.object(gates, "_site_pth_path", return_value=pth_path), \
                    patch.object(gates.subprocess, "run", side_effect=fake_run), \
                    redirect_stdout(hit_buf):
                gates.prefetch("darwin-arm64", "31", "b" * 64)
            self.assertEqual(record_calls, [("runs/42/artifacts", "artifacts")])
            self.assertEqual(download_calls, [(31, "ui/out", "darwin-arm64", False, True)])
            self.assertEqual(gh_out.read_text(), "")
            self.assertIn("pip_mode=site-hit", hit_buf.getvalue())
            self.assertFalse(any("pip" in c for c in called))
            self.assertIn("site.addsitedir(", pth_path.read_text())

            # Non-main cache miss installs online directly without building a site cache.
            called.clear()
            record_calls.clear()
            download_calls.clear()
            gh_out.write_text("")
            pth_path.unlink(missing_ok=True)
            with patch.dict("os.environ", {
                **base_env, "GITHUB_REF": "refs/heads/gh-readonly-queue/main/pr-1", "PIP_CACHE_HIT": "false",
            }), patch.object(gates, "records", side_effect=fake_records), \
                    patch.object(gates, "download", side_effect=fake_download), \
                    patch.object(gates, "_site_pth_path", return_value=pth_path), \
                    patch.object(gates.subprocess, "run", side_effect=fake_run), \
                    redirect_stdout(io.StringIO()):
                gates.prefetch("win32-x64", "31", "b" * 64)
            self.assertEqual(record_calls, [("runs/42/artifacts", "artifacts")])
            self.assertEqual(download_calls, [(31, "ui/out", "win32-x64", False, True)])
            self.assertEqual(gh_out.read_text(), "")
            self.assertFalse(any("--target" in c for c in called))
            self.assertFalse(pth_path.exists())

            # Corrupt/mismatched site cache marker removes .pth and falls back to online pip install cleanly.
            called.clear()
            (site_dir / gates.PIP_SITE_MARKER).write_text("stale\n", encoding="utf-8")
            pth_path.write_text("stale\n", encoding="utf-8")
            with patch.dict("os.environ", {**base_env, "GITHUB_REF": "refs/heads/main", "PIP_CACHE_HIT": "true"}), \
                    patch.object(gates, "records", side_effect=fake_records), \
                    patch.object(gates, "download", side_effect=fake_download), \
                    patch.object(gates, "_site_pth_path", return_value=pth_path), \
                    patch.object(gates.subprocess, "run", side_effect=fake_run), \
                    redirect_stdout(io.StringIO()):
                gates.prefetch("win32-x64", "31", "b" * 64)
            self.assertEqual(sum("pip" in c for c in called), 1)
            self.assertFalse(any("--target" in c for c in called))
            self.assertFalse(pth_path.exists())
            self.assertEqual(gh_out.read_text(), "")

            # Download failure logs cleanly inside its group and exits non-zero without writing trace receipt.
            receipt = Path(tmp) / "zan-verified-trace"
            receipt.unlink(missing_ok=True)
            err_buf = io.StringIO()
            def fail_trace(row, dest, platform=None, *, trace=False, log=None):
                if log is not None:
                    log.write("simulated trace error\n")
                if trace:
                    raise subprocess.CalledProcessError(7, ["verify"])
            with patch.dict("os.environ", {**base_env, "GITHUB_REF": "refs/heads/main", "PIP_CACHE_HIT": "true"}), \
                    patch.object(gates, "records", side_effect=fake_records), \
                    patch.object(gates, "download", side_effect=fail_trace), \
                    patch.object(gates, "_site_pth_path", return_value=pth_path), \
                    patch.object(gates.subprocess, "run", side_effect=fake_run), \
                    redirect_stdout(err_buf), \
                    self.assertRaises(SystemExit) as ctx:
                gates.prefetch("darwin-arm64", "31", "b" * 64, "32", "a" * 64)
            self.assertEqual(ctx.exception.code, 7)
            self.assertFalse(receipt.exists())
            self.assertIn("::group::prefetch trace (exit 7,", err_buf.getvalue())
            self.assertIn("simulated trace error", err_buf.getvalue())

            # records() must run concurrently with pip and sync, never blocking their start.
            import threading as _threading
            pip_started = _threading.Event()
            sync_started = _threading.Event()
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
            with patch.dict("os.environ", {**base_env, "GITHUB_REF": "refs/heads/main", "PIP_CACHE_HIT": "true"}), \
                    patch.object(gates, "records", side_effect=slow_records), \
                    patch.object(gates, "download", side_effect=fake_download), \
                    patch.object(gates, "_site_pth_path", return_value=pth_path), \
                    patch.object(gates.subprocess, "run", side_effect=signal_run), \
                    redirect_stdout(io.StringIO()):
                gates.prefetch("darwin-arm64", "31", "b" * 64, "32", "a" * 64)

            # records() failure reports cleanly under artifact group without writing trace receipt.
            receipt.unlink(missing_ok=True)
            err_buf = io.StringIO()
            with patch.dict("os.environ", {**base_env, "GITHUB_REF": "refs/heads/main", "PIP_CACHE_HIT": "true"}), \
                    patch.object(gates, "records", side_effect=RuntimeError("api boom")), \
                    patch.object(gates, "download", side_effect=fake_download), \
                    patch.object(gates, "_site_pth_path", return_value=pth_path), \
                    patch.object(gates.subprocess, "run", side_effect=fake_run), \
                    redirect_stdout(err_buf), \
                    self.assertRaises(SystemExit) as ctx:
                gates.prefetch("darwin-arm64", "31", "b" * 64, "32", "a" * 64)
            self.assertEqual(ctx.exception.code, 1)
            self.assertFalse(receipt.exists())
            self.assertIn("::group::prefetch artifact (exit 1,", err_buf.getvalue())
            self.assertIn("api boom", err_buf.getvalue())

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
            receipt.write_text("99 sha256:" + "b" * 64 + "\n")
            res = subprocess.run(["bash", "-ec", stub + verify_script],
                                 env={**base_env, "ZAN_PREFETCHED": "1"}, capture_output=True, text=True)
            self.assertNotEqual(res.returncode, 0)
            self.assertEqual(calls.read_text(), "")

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
        co_step = desktop.split("- name: Checkout repository\n", 1)[1].split("\n      - uses:", 1)[0]
        co_script = co_step.split("run: |\n", 1)[1]
        co_lines = [line[10:] if line.startswith("          ") else "" for line in co_script.splitlines()]
        co_body = "\n".join(co_lines) + "\n"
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
                self.assertIn("[timing] checkout ", res.stdout)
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
            (win / "zan_invar_shell.dll").write_bytes(marker)
            # A host before 0.5.26: one library, whatever the checked-in manifest says.
            with patch.object(win_mod, "libraries", return_value=(win_mod.LOCAL,)):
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
        tier_step = ci.split("- name: Resolve browser tier\n", 1)[1].split("run: |\n", 1)[1]
        tier_lines = []
        for line in tier_step.splitlines():
            if line and not line.startswith("          "):
                break
            tier_lines.append(line[10:] if len(line) >= 10 else "")
        tier_script = "\n".join(tier_lines) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            for event, inp, want in (
                ("merge_group", "full", "smoke"),
                ("push", "full", "smoke"),
                ("pull_request", "full", "smoke"),
                ("schedule", "smoke", "full"),
                ("workflow_dispatch", "", "full"),
                ("workflow_dispatch", "full", "full"),
                ("workflow_dispatch", "smoke", "smoke"),
            ):
                out = Path(tmp, f"tier-{event}-{inp}.out")
                res = subprocess.run(
                    ["bash", "-e", "-c", tier_script],
                    env={"PATH": "/usr/bin:/bin", "EVENT_NAME": event, "INPUT_TIER": inp, "GITHUB_OUTPUT": str(out)},
                    capture_output=True, text=True,
                )
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(out.read_text(), f"tier={want}\n")

            bad_out = Path(tmp, "tier-bad.out")
            res = subprocess.run(
                ["bash", "-e", "-c", tier_script],
                env={"PATH": "/usr/bin:/bin", "EVENT_NAME": "workflow_dispatch", "INPUT_TIER": "invalid",
                     "GITHUB_OUTPUT": str(bad_out)},
                capture_output=True, text=True,
            )
            self.assertNotEqual(res.returncode, 0)

        # Exercise the exact Run browser suites step from browser-desktops.yml.
        suites_step = desktop.split("- name: Run browser suites\n", 1)[1].split("run: |\n", 1)[1]
        suites_lines = []
        for line in suites_step.splitlines():
            if line and not line.startswith("          "):
                break
            suites_lines.append(line[10:] if len(line) >= 10 else "")
        suites_script = "\n".join(suites_lines) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            calls_log = Path(tmp, "calls.log")
            stub = f'python() {{ printf "%s\\n" "$*" >> "{calls_log}"; }}\n'
            for tier in ("smoke", "full"):
                calls_log.write_text("")
                res = subprocess.run(
                    ["bash", "-e", "-c", stub + suites_script],
                    env={
                        "PATH": "/usr/bin:/bin",
                        "CANDIDATE_FLAG": "--ui",
                        "CANDIDATE": "ui/out/libzan_remote.dylib",
                        "BROWSER_TIER": tier,
                        "TRACE_ID": "12345",
                    },
                    capture_output=True, text=True,
                )
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(
                    calls_log.read_text().strip(),
                    f"ui/scripts/real_browser/profiles.py --suite ci --tier {tier} "
                    "--ui ui/out/libzan_remote.dylib --trace-ui ui/out/trace/libzan_remote.dylib",
                )

            # Empty TRACE_ID must fail closed before invoking python.
            calls_log.write_text("")
            res = subprocess.run(
                ["bash", "-e", "-c", stub + suites_script],
                env={
                    "PATH": "/usr/bin:/bin",
                    "CANDIDATE_FLAG": "--ui",
                    "CANDIDATE": "ui/out/libzan_remote.dylib",
                    "BROWSER_TIER": "smoke",
                    "TRACE_ID": "",
                },
                capture_output=True, text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertEqual(calls_log.read_text(), "")

            # Invalid BROWSER_TIER must fail closed before invoking python.
            res = subprocess.run(
                ["bash", "-e", "-c", stub + suites_script],
                env={
                    "PATH": "/usr/bin:/bin",
                    "CANDIDATE_FLAG": "--ui",
                    "CANDIDATE": "ui/out/libzan_remote.dylib",
                    "BROWSER_TIER": "fast",
                    "TRACE_ID": "12345",
                },
                capture_output=True, text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertEqual(calls_log.read_text(), "")


if __name__ == "__main__":
    unittest.main(verbosity=2)
