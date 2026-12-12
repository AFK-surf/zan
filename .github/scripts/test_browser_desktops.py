"""Offline job, artifact and workflow fixtures. No Actions calls or release builds."""
from contextlib import redirect_stdout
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


class DesktopTest(unittest.TestCase):
    def check(self, platform="win32-x64", skew=150, change=lambda jobs: None):
        row, jobs = fixture(platform, skew)
        change(jobs)
        with redirect_stdout(io.StringIO()) as out:
            gates.check(jobs, 42, 2, platform, row, True, publish=True)
        return out.getvalue()

    def test_wall_clock_includes_skew_and_cleanup(self):
        for platform in ("darwin-arm64", "win32-x64"):
            self.assertIn("start skew 150s, wall 300s", self.check(platform))
            with self.assertRaisesRegex(ValueError, "301s"):
                self.check(platform, 151)
        with self.assertRaisesRegex(ValueError, "301s"):
            self.check(change=lambda js: js[1].update(completed_at=stamp(301)))

    def test_multiselect_only_after_ci_profiles_within_wall(self):
        for platform in ("darwin-arm64", "win32-x64"):
            row, jobs = fixture(platform, skew=0)
            steps = jobs[0]["steps"]
            probe = step("Run multiselect", 180, 200)
            steps[3] = step("Run sidebar", 200, 299)
            jobs[0]["completed_at"] = stamp(300)
            with redirect_stdout(io.StringIO()):
                for extra in ([], [probe, probe], [dict(probe, conclusion="skipped")],
                              [dict(probe, conclusion="failure")], [dict(probe, started_at=stamp(179))]):
                    with self.assertRaises(ValueError):
                        gates.check([dict(jobs[0], steps=steps + extra), jobs[1]], 42, 2, platform, row, False)
                steps.insert(3, probe)
                gates.check(jobs, 42, 2, platform, row, False)
                with self.assertRaisesRegex(ValueError, "Invalid sidebar timings"):
                    with patch.dict(steps[4], started_at=stamp(199)):
                        gates.check(jobs, 42, 2, platform, row, False)
                with self.assertRaisesRegex(ValueError, "Unexpected multiselect"):
                    gates.check(jobs, 42, 2, platform, row, True)
                jobs[0]["completed_at"] = stamp(301)
                with self.assertRaisesRegex(ValueError, "301s"):
                    gates.check(jobs, 42, 2, platform, row, False)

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
        for index, end in ((0, 181), (1, 291)):
            with self.assertRaisesRegex(ValueError, "exceeded"):
                self.check(change=lambda js: js[index]["steps"][2].update(completed_at=stamp(end)))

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
        desktop = (workflows / "browser-desktops.yml").read_text()
        self.assertIn("suite: [profiles, layout]", desktop)
        self.assertIn("timeout-minutes: ${{ matrix.suite == 'profiles' && 3 || 2 }}", desktop)
        self.assertIn('profiles.py --suite "$SUITE" "$CANDIDATE_FLAG" "$CANDIDATE"', desktop)
        sidebar = desktop.split("- name: Run multiselect", 1)[1].split("- name: Run sidebar", 1)[1]
        sidebar = sidebar.split("- name: Uninstall candidate", 1)[0]
        self.assertIn("if: success() && matrix.suite == 'profiles'", sidebar)
        self.assertIn("inputs.version != '' || steps.multiselect.outcome == 'success'", sidebar)
        self.assertIn("timeout-minutes: 2", sidebar)
        self.assertIn('profiles.py --suite sidebar --exe "${CANDIDATE:?}"', sidebar)
        self.assertIn('profiles.py --suite sidebar --exe "${ENGINE_EXE:?}" --ui "${CANDIDATE:?}"', sidebar)
        self.assertEqual(desktop.count("uses: ./.github/actions/real-browser"), 1)
        self.assertIn("needs: desktop", desktop)
        self.assertIn("browser_desktops.py check", desktop)
        for source, jobs in (("ci", ("native-ui", "native-ui-win")), ("release", ("macos-arm64", "windows-x64"))):
            text = (workflows / f"{source}.yml").read_text()
            self.assertEqual(text.count("uses: ./.github/workflows/browser-desktops.yml"), 2)
            self.assertEqual(text.count("id: candidate\n"), 2)
            for platform, job in zip(("darwin-arm64", "win32-x64"), jobs):
                kind = "release" if source == "release" else "browser"
                self.assertEqual(text.count(f"name: zan-{kind}-{platform}-attempt-"+"${{ github.run_attempt }}"), 1)
                self.assertIn(f"name: Browser {platform}\n", text)
                self.assertIn("artifact_id: ${{ needs."+job+".outputs.artifact_id }}", text)
                self.assertIn("digest: ${{ needs."+job+".outputs.digest }}", text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
