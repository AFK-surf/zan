"""Offline job, artifact and workflow fixtures. No Actions calls or release builds."""
from contextlib import redirect_stderr, redirect_stdout
from datetime import datetime, timezone
import hashlib
import io
from pathlib import Path, PureWindowsPath
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

import browser_desktops as gates


def stamp(seconds):
    return datetime.fromtimestamp(seconds, timezone.utc).isoformat()


def step(name, start=0, end=1):
    return dict(name=name, conclusion="success", started_at=stamp(start), completed_at=stamp(end))


def fixture(platform, skew=150):
    row = dict(id=31, digest="sha256:" + "b"*64, name=f"zan-release-{platform}-attempt-2",
               workflow_run={"id": 42}, expired=False)
    jobs = []
    for name, start, duration in (("profiles", 0, 160), ("layout", skew, 120), ("Wall clock", 301, 1)):
        items = [step(f"Verify artifact 31 {row['digest']}", start, start+4),
                 step("Prepare browser", start+5, start+20), step(f"Run {name}", start+20, start+20+duration)]
        end = start + duration + 30
        if name == "profiles":
            items.append(step("Run sidebar", 180, 236))
            end += 56
        if platform == "win32-x64":
            items.extend([step("Install candidate Setup"), step("Verify installed signatures"),
                          step("Uninstall candidate", end-5, end)])
        else:
            items.append(step("Unpack candidate app"))
        jobs.append(dict(name=f"Browser {platform} / {name}", status="completed", conclusion="success",
                         run_id=42, run_attempt=2, created_at=stamp(0), started_at=stamp(start),
                         completed_at=stamp(end),
                         steps=items if name != "Wall clock" else [step("Check both desktops")]))
    return row, jobs


def ci_fixture(platform, skew):
    row, jobs = fixture(platform, skew)
    row["name"] = f"zan-browser-{platform}-attempt-2"
    a, b = jobs[:2]
    a["steps"] = a["steps"][:3] + [step("Run multiselect", 180, 200), step("Run sidebar", 200, 256)]
    a["completed_at"] = stamp(266)
    trace = dict(id=32, digest="sha256:" + "a"*64)
    finish = skew + 140
    b["steps"] = b["steps"][:3] + [step(f"Verify trace 32 {trace['digest']}", finish, finish+10),
                                  step("Run trace", finish+10, finish+130)]
    b["completed_at"] = stamp(finish+140)
    return row, jobs, trace


class DesktopTest(unittest.TestCase):
    def check(self, platform="win32-x64", skew=150, change=lambda jobs: None):
        row, jobs = fixture(platform, skew)
        change(jobs)
        with redirect_stdout(io.StringIO()) as out:
            gates.check(jobs, 42, 2, platform, row, True, publish=True)
        return out.getvalue()

    def test_wall_clock_measures_each_job_not_runner_start_skew(self):
        for platform in ("darwin-arm64", "win32-x64"):
            self.assertIn("start skew 150s, max job 246s, wall 300s", self.check(platform))

            def skewed_healthy_jobs(jobs):
                jobs[0]["steps"][1] = step("Prepare browser", 5, 15)
                jobs[0]["steps"][2] = step("Run profiles", 15, 139)
                jobs[0]["steps"][3] = step("Run sidebar", 139, 175)
                if platform == "win32-x64":
                    jobs[0]["steps"][-1] = step("Uninstall candidate", 178, 183)
                jobs[0]["completed_at"] = stamp(183)
                jobs[1]["steps"][0]["started_at"] = stamp(182)
                jobs[1]["steps"][0]["completed_at"] = stamp(186)
                jobs[1]["steps"][1] = step("Prepare browser", 187, 197)
                jobs[1]["steps"][2] = step("Run layout", 197, 274)
                if platform == "win32-x64":
                    jobs[1]["steps"][-1] = step("Uninstall candidate", 321, 326)
                jobs[1]["completed_at"] = stamp(326)

            out = self.check(platform, skew=182, change=skewed_healthy_jobs)
            self.assertIn("start skew 182s, max job 183s, wall 326s", out)

            with self.assertRaisesRegex(ValueError, "301s"):
                self.check(platform, change=lambda js: js[0].update(completed_at=stamp(301)))
            with self.assertRaisesRegex(ValueError, "301s"):
                self.check(platform, change=lambda js: js[1].update(completed_at=stamp(451)))

    def test_multiselect_only_after_ci_profiles_within_wall(self):
        for platform in ("darwin-arm64", "win32-x64"):
            row, jobs, trace = ci_fixture(platform, skew=0)
            steps = jobs[0]["steps"]
            probe = steps.pop(3)
            steps[3] = step("Run sidebar", 200, 299)
            jobs[0]["completed_at"] = stamp(300)
            with redirect_stdout(io.StringIO()):
                for extra in ([], [probe, probe], [dict(probe, conclusion="skipped")],
                              [dict(probe, conclusion="failure")], [dict(probe, started_at=stamp(179))]):
                    with self.assertRaises(ValueError):
                        changed = dict(jobs[0], steps=steps[:3] + extra + steps[3:])
                        gates.check([changed, jobs[1]], 42, 2, platform, row, False, trace=trace)
                steps.insert(3, probe)
                gates.check(jobs, 42, 2, platform, row, False, trace=trace)
                with self.assertRaisesRegex(ValueError, "Invalid sidebar timings"):
                    with patch.dict(steps[4], started_at=stamp(199)):
                        gates.check(jobs, 42, 2, platform, row, False, trace=trace)
                with self.assertRaisesRegex(ValueError, "Unexpected multiselect"):
                    self.check(platform, change=lambda js: js[0]["steps"].insert(3, probe))
                jobs[0]["completed_at"] = stamp(301)
                with self.assertRaisesRegex(ValueError, "301s"):
                    gates.check(jobs, 42, 2, platform, row, False, trace=trace)

    def test_sidebar_required_for_new_and_reused_releases(self):
        for platform in ("win32-x64", "darwin-arm64"):
            row, jobs = fixture(platform)
            steps = jobs[0]["steps"]
            sidebar = steps.pop(3)
            for publish in (False, True):
                for extra in ([], [sidebar, sidebar], [dict(sidebar, conclusion="skipped")],
                              [dict(sidebar, conclusion="failure")], [dict(sidebar, started_at=stamp(179))]):
                    with self.subTest(platform=platform, publish=publish, extra=extra), \
                            redirect_stdout(io.StringIO()), self.assertRaises(ValueError):
                        gates.check([dict(jobs[0], steps=steps + extra), *jobs[1:]], 42, 2, platform, row,
                                    True, publish=publish)
            steps.insert(3, sidebar)
            with redirect_stdout(io.StringIO()):
                with patch.dict(jobs[1], steps=jobs[1]["steps"] + [sidebar]), self.assertRaisesRegex(
                        ValueError, "Unexpected sidebar"):
                    gates.check(jobs, 42, 2, platform, row, True)
                if platform == "win32-x64":
                    with patch.dict(steps[-1], started_at=stamp(235)), self.assertRaisesRegex(
                            ValueError, "before uninstall"):
                        gates.check(jobs, 42, 2, platform, row, True)

    def test_sidebar_limit_inside_platform_wall(self):
        row, jobs = fixture("darwin-arm64", skew=0)
        jobs[0]["steps"][2] = step("Run profiles", 20, 170)
        jobs[0]["steps"][3] = step("Run sidebar", 170, 290)
        jobs[0]["completed_at"] = stamp(295)
        with redirect_stdout(io.StringIO()):
            gates.check(jobs, 42, 2, "darwin-arm64", row, True, publish=True)
            jobs[0]["steps"][3]["completed_at"] = stamp(291)
            with self.assertRaisesRegex(ValueError, "Sidebar exceeded 120s"):
                gates.check(jobs, 42, 2, "darwin-arm64", row, True, publish=True)

    def test_suite_budgets(self):
        for platform, index, end in (("darwin-arm64", 0, 181), ("darwin-arm64", 1, 291), ("win32-x64", 1, 291)):
            with self.subTest(platform=platform, index=index, end=end), \
                    self.assertRaisesRegex(ValueError, "exceeded"):
                self.check(platform, change=lambda js: js[index]["steps"][2].update(completed_at=stamp(end)))

    def test_release_windows_profiles_budget_allows_install_and_signing(self):
        def set_win_profiles(jobs, prepare, tests):
            finish = prepare + tests
            jobs[0]["steps"][1] = step("Prepare browser", 40, prepare)
            jobs[0]["steps"][2] = step("Run profiles", prepare, finish)
            jobs[0]["steps"][3] = step("Run sidebar", finish, finish + 10)
            jobs[0]["steps"][-1] = step("Uninstall candidate", finish + 15, finish + 20)
            jobs[0]["completed_at"] = stamp(finish + 20)

        out = self.check("win32-x64", change=lambda js: set_win_profiles(js, 52, 131))
        self.assertIn("win32-x64 profiles: queued 0s, prepare 52s, tests 131s", out)
        with self.assertRaisesRegex(ValueError, "profiles exceeded 180s"):
            self.check("win32-x64", change=lambda js: set_win_profiles(js, 52, 189))
        with self.assertRaisesRegex(ValueError, "Profiles including preparation exceeded 240s"):
            self.check("win32-x64", change=lambda js: set_win_profiles(js, 61, 180))
        with self.assertRaisesRegex(ValueError, "Profiles including preparation exceeded 180s"):
            def mac_over(jobs):
                jobs[0]["steps"][2] = step("Run profiles", 20, 181)
                jobs[0]["steps"][3] = step("Run sidebar", 181, 236)
            self.check("darwin-arm64", change=mac_over)
        for platform in ("darwin-arm64", "win32-x64"):
            row, jobs, trace = ci_fixture(platform, skew=0)
            jobs[0]["steps"][2] = step("Run profiles", 20, 181)
            jobs[0]["steps"][3] = step("Run multiselect", 181, 200)
            with self.subTest(platform=platform), redirect_stdout(io.StringIO()), \
                    self.assertRaisesRegex(ValueError, "Profiles including preparation exceeded 180s"):
                gates.check(jobs, 42, 2, platform, row, False, trace=trace)

    def test_incomplete_wrong_attempt_and_unsuccessful_jobs(self):
        for index in range(3):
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
        for i in (0, 1):
            with self.assertRaises(ValueError):
                self.check(change=lambda js: js[i]["steps"].append(js[i]["steps"][2]))
            for part, other in (("31", "32"), ("b"*64, "a"*64)):
                def swap(jobs):
                    s = jobs[i]["steps"][0]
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
                patch.object(gates, "api", return_value=["gh"]), \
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
                row["digest"] = "sha256:" + hashlib.sha256(archive.read_bytes()).hexdigest()
                with patch.object(gates, "api", return_value=[sys.executable, "-c",
                                  "import sys;sys.stdout.buffer.write(open(sys.argv[1],'rb').read())", str(archive)]):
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
            row["digest"] = "sha256:" + hashlib.sha256(archive.read_bytes()).hexdigest()
            counter = Path(tmp, "attempts.txt")
            helper = (
                "import pathlib, sys\n"
                "c = pathlib.Path(sys.argv[1])\n"
                "n = int(c.read_text()) + 1 if c.exists() else 1\n"
                "c.write_text(str(n))\n"
                "if n == 1:\n"
                "    sys.stdout.buffer.write(b'corrupt-partial-zip-1')\n"
                "    sys.stderr.write('read tcp 10.0.0.1:443: operation timed out\\n')\n"
                "    sys.exit(1)\n"
                "if n == 2:\n"
                "    sys.stdout.buffer.write(b'corrupt-partial-zip-2')\n"
                "    sys.stderr.write('tls handshake timeout\\n')\n"
                "    sys.exit(1)\n"
                "sys.stdout.buffer.write(pathlib.Path(sys.argv[2]).read_bytes())\n"
            )
            sleeps = []
            dest = Path(tmp, "out")
            err = io.StringIO()
            with patch.object(gates, "api", return_value=[sys.executable, "-c", helper, str(counter), str(archive)]), \
                    patch.object(gates.time, "sleep", side_effect=sleeps.append), \
                    redirect_stderr(err):
                gates.download(row, dest)
            self.assertEqual(int(counter.read_text()), 3)
            self.assertEqual(sleeps, [2, 5])
            self.assertEqual((dest / "good.dll").read_text(), "fixture")
            log = err.getvalue()
            self.assertIn("attempt 1/3 failed (exit 1): read tcp 10.0.0.1:443: operation timed out; retrying in 2s", log)
            self.assertIn("attempt 2/3 failed (exit 1): tls handshake timeout; retrying in 5s", log)

    def test_download_fails_after_exhausting_retries(self):
        row, _ = fixture("win32-x64")
        with tempfile.TemporaryDirectory() as tmp:
            counter = Path(tmp, "attempts.txt")
            helper = (
                "import pathlib, sys\n"
                "c = pathlib.Path(sys.argv[1])\n"
                "n = int(c.read_text()) + 1 if c.exists() else 1\n"
                "c.write_text(str(n))\n"
                "sys.stdout.buffer.write(b'partial-bytes')\n"
                "sys.stderr.write('read tcp 10.0.0.1:443: operation timed out\\n')\n"
                "sys.exit(1)\n"
            )
            sleeps = []
            dest = Path(tmp, "out")
            err = io.StringIO()
            with patch.object(gates, "api", return_value=[sys.executable, "-c", helper, str(counter)]), \
                    patch.object(gates.time, "sleep", side_effect=sleeps.append), \
                    redirect_stderr(err), \
                    self.assertRaises(subprocess.CalledProcessError):
                gates.download(row, dest)
            self.assertEqual(int(counter.read_text()), 3)
            self.assertEqual(sleeps, [2, 5])
            self.assertFalse(dest.exists())
            log = err.getvalue()
            self.assertIn("attempt 1/3 failed (exit 1): read tcp 10.0.0.1:443: operation timed out; retrying in 2s", log)
            self.assertIn("attempt 2/3 failed (exit 1): read tcp 10.0.0.1:443: operation timed out; retrying in 5s", log)
            self.assertIn("attempt 3/3 failed (exit 1): read tcp 10.0.0.1:443: operation timed out", log)

    def test_ci_trace_follows_layout_and_counts_toward_wall_clock(self):
        def check(change=lambda a, b: None):
            row, jobs, trace = ci_fixture("win32-x64", 20)
            a, b = jobs[:2]
            change(a, b)
            with redirect_stdout(io.StringIO()):
                gates.check(jobs, 42, 2, "win32-x64", row, False, trace=trace)
        check()
        with self.assertRaisesRegex(ValueError, "Run sidebar"):
            check(lambda a, b: a["steps"].pop(4))
        with self.assertRaisesRegex(ValueError, "Invalid sidebar timings"):
            check(lambda a, b: a.update(completed_at=stamp(255)))
        for bad in ("skipped", "failure", "cancelled"):
            for index in (-2, -1):
                with self.assertRaisesRegex(ValueError, bad):
                    check(lambda a, b: b["steps"][index].update(conclusion=bad))
        for index in (-1, -2, 2):
            for action in (lambda a, b: b["steps"].pop(index),
                           lambda a, b: b["steps"].append(b["steps"][index]),
                           lambda a, b: b["steps"][index].update(conclusion="skipped")):
                with self.assertRaises(ValueError):
                    check(action)
        for action in (lambda a, b: b["steps"][-2].update(started_at=stamp(159)),
                       lambda a, b: b["steps"][-2].update(completed_at=stamp(171)),
                       lambda a, b: b["steps"].insert(2, b["steps"].pop()),
                       lambda a, b: b["steps"][-2].update(name="Verify trace 31 sha256:" + "b"*64),
                       lambda a, b: b["steps"].append(step("Verify trace 33 sha256:" + "b"*64)),
                       lambda a, b: b["steps"].append(a["steps"][3]),
                       lambda a, b: b["steps"].append(a["steps"][4]),
                       lambda a, b: a["steps"].append(b["steps"][-2]),
                       lambda a, b: a["steps"].append(b["steps"][-1])):
            with self.assertRaises(ValueError):
                check(action)
        with self.assertRaisesRegex(ValueError, "Trace exceeded"):
            check(lambda a, b: b["steps"][-1].update(completed_at=stamp(291)))
        check(lambda a, b: b.update(completed_at=stamp(320)))
        with self.assertRaisesRegex(ValueError, "301s"):
            check(lambda a, b: b.update(completed_at=stamp(321)))
        for i in (0, 1):
            with self.assertRaisesRegex(ValueError, "Unexpected trace"):
                self.check(change=lambda jobs: jobs[i]["steps"].append(step("Run trace")))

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
                row["digest"] = "sha256:" + hashlib.sha256(archive.read_bytes()).hexdigest()
                with patch.object(gates, "api", return_value=[sys.executable, "-c",
                                  "import sys;sys.stdout.buffer.write(open(sys.argv[1],'rb').read())", str(archive)]):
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
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp, "fixture.zip")
            for trace in (False, True):
                with zipfile.ZipFile(archive, "w") as z:
                    z.writestr("zan_invar_shell.dll", b"ZAN_TEST_ACTION_TRACE_FILE" if trace else b"production")
                row["digest"] = "sha256:" + hashlib.sha256(archive.read_bytes()).hexdigest()
                with patch.object(gates, "api", return_value=[sys.executable, "-c",
                                  "import sys;sys.stdout.buffer.write(open(sys.argv[1],'rb').read())", str(archive)]):
                    dest = Path(tmp, str(trace))
                    with self.assertRaisesRegex(ValueError, "marker"):
                        gates.download(row, dest, "win32-x64", trace=not trace)
                    with self.assertRaisesRegex(ValueError, "Wrong CI library"):
                        gates.download(row, dest, "darwin-arm64", trace=trace)
                    self.assertFalse(dest.exists())
                    gates.download(row, dest, "win32-x64", trace=trace)

    def test_windows_verify_step_exports_the_current_git_bash(self):
        desktop = (Path(__file__).resolve().parents[1] / "workflows/browser-desktops.yml").read_text()
        step = desktop.split("- name: Verify artifact ", 1)[1].split("\n      - name:", 1)[0]
        setup, _ = step.split("python .github/scripts/browser_desktops.py download", 1)
        script = setup.split("run: |\n", 1)[1]
        mock = r'''
            cygpath() {
                [[ $# == 2 && $1 == -w ]] || return 1
                printf 'C:%s\n' "$2"
            }
            RUNNER_OS=Windows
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
        self.assertIn("timeout-minutes: 5\n", desktop)
        self.assertIn("suite: [profiles, layout]", desktop)
        self.assertIn("timeout-minutes: ${{ matrix.suite == 'profiles' && 3 || 2 }}", desktop)
        self.assertIn('profiles.py --suite "$SUITE" "$CANDIDATE_FLAG" "$CANDIDATE"', desktop)
        sidebar = desktop.split("- name: Run multiselect", 1)[1].split("- name: Run sidebar", 1)[1]
        sidebar = sidebar.split("- name: Verify trace ", 1)[0]
        self.assertIn("if: success() && matrix.suite == 'profiles'", sidebar)
        self.assertIn("inputs.version != '' || steps.multiselect.outcome == 'success'", sidebar)
        self.assertIn("timeout-minutes: 2", sidebar)
        self.assertIn('profiles.py --suite sidebar --exe "${CANDIDATE:?}"', sidebar)
        self.assertIn('profiles.py --suite sidebar --exe "${ENGINE_EXE:?}" --ui "${CANDIDATE:?}"', sidebar)
        self.assertEqual(desktop.count("uses: ./.github/actions/real-browser"), 1)
        gate = "if: inputs.version == '' && matrix.suite == 'layout' && inputs.trace_id != ''"
        self.assertEqual(desktop.count(gate), 2)
        self.assertIn("Run trace\n        " + gate + "\n        timeout-minutes: 2", desktop)
        self.assertLess(desktop.index("Run ${{ matrix.suite }}"), desktop.index("Verify trace "))
        self.assertLess(desktop.index("Verify trace "), desktop.index("Run trace"))
        self.assertEqual(desktop.count("ZAN_REQUIRE_ACTION_TRACE: '1'"), 1)
        self.assertIn('profiles.py --suite profiles --ui "ui/out/trace/${CANDIDATE##*/}"', desktop)
        # Soak job uses a dedicated non-matrix job with its own real-browser preparation and trace gate.
        self.assertNotIn("strategy:", soak)
        self.assertEqual(soak.count("uses: ./.github/actions/real-browser"), 1)
        self.assertEqual(soak.count("ZAN_REQUIRE_ACTION_TRACE: '1'"), 1)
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
            row, jobs, trace = ci_fixture(platform, skew=0)
            skipped_desktops = [
                dict(jobs[0], status="completed", conclusion="skipped", steps=[]),
                dict(jobs[1], status="completed", conclusion="skipped", steps=[]),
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
            with redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, "Expected profiles desktop job to be skipped"):
                gates.check(jobs_d, 42, 2, platform, row_d, False, repeats=8, suites="profiles")

            # Release checks can never run soak mode.
            row_rel, jobs_rel, _ = soak_fixture(platform, suites="profiles", prepare=20, profiles_dur=100)
            with self.assertRaisesRegex(ValueError, "Release checks require"):
                gates.check(jobs_rel, 42, 2, platform, row_rel, True, repeats=8, suites="profiles")
            with self.assertRaisesRegex(ValueError, "Release checks require"):
                gates.check(jobs_rel, 42, 2, platform, row_rel, True, repeats=2, suites="all")

        # Default mode fails if soak job unexpectedly ran instead of being skipped.
        row, jobs, trace = ci_fixture("win32-x64", skew=0)
        soak_ran = dict(jobs[0], name="Browser win32-x64 / soak", conclusion="success")
        with redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, "Unexpected soak job run"):
            gates.check([*jobs, soak_ran], 42, 2, "win32-x64", row, False, trace=trace)

        for bad_repeats in (0, 9, -1, True, "8"):
            with self.assertRaisesRegex(ValueError, "Invalid repeats"):
                gates.check(jobs, 42, 2, "win32-x64", row, False, trace=trace, repeats=bad_repeats)
        for bad_suites in ("", "layout", "both"):
            with self.assertRaisesRegex(ValueError, "Invalid suites"):
                gates.check(jobs, 42, 2, "win32-x64", row, False, trace=trace, suites=bad_suites)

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
            "repeats: ${{ needs.changes.outputs.browser_repeats }}",
            "suites: ${{ needs.changes.outputs.browser_suites }}",
        ):
            self.assertIn(snippet, ci)
        self.assertEqual(ci.count("repeats: ${{ needs.changes.outputs.browser_repeats }}"), 2)
        self.assertEqual(ci.count("suites: ${{ needs.changes.outputs.browser_suites }}"), 2)

        # browser-desktops.yml keeps desktop 100% original (5m timeout) and isolates soak in its own 25m job.
        for snippet in (
            "      repeats:\n        type: string\n        default: '1'\n",
            "      suites:\n        type: string\n        default: 'all'\n",
        ):
            self.assertIn(snippet, full_bd)
        self.assertIn("    if: inputs.repeats == '1' && inputs.suites == 'all'\n", desktop)
        self.assertIn("    runs-on: ${{ inputs.platform == 'win32-x64' && 'windows-2022' || 'macos-15' }}\n", desktop)
        self.assertIn("    timeout-minutes: 5\n", desktop)
        self.assertIn('      ZAN_DISABLE_CRASH_UPLOAD: "1"\n', desktop)
        self.assertIn("          name: browser-crashes-win32-x64-${{ matrix.suite }}-${{ github.run_attempt }}\n", desktop)

        self.assertIn("    if: inputs.version == '' && (inputs.repeats != '1' || inputs.suites != 'all')\n", soak)
        self.assertIn("    runs-on: ${{ inputs.platform == 'win32-x64' && 'windows-2022' || 'macos-15' }}\n", soak)
        self.assertIn("    timeout-minutes: 25\n", soak)
        self.assertIn('      ZAN_DISABLE_CRASH_UPLOAD: "1"\n', soak)
        self.assertIn("          name: browser-crashes-win32-x64-soak-${{ github.run_attempt }}\n", soak)
        self.assertIn("          SOAK_REPEATS: ${{ inputs.repeats }}\n", budget)
        self.assertIn("          SOAK_SUITES: ${{ inputs.suites }}\n", budget)
        self.assertNotIn("repeats:", release)
        self.assertNotIn("suites:", release)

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


if __name__ == "__main__":
    unittest.main(verbosity=2)
