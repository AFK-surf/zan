"""Exercise Settings on the candidate browser in an isolated user-data directory."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
import plistlib
from pathlib import Path
import subprocess
import sys
import time

import websocket

import layout
from address_search import check_search, search_provider
from crashpad import WIND_DOWN, environment, no_dumps, verify_handler
from session_recovery import verify_recovery
from window_actions import exercise as check_windows
from userdata import read, scratch, settle
from tabs import check_tabs

NAME = "BrowserProfile"
RENAMED = "RenamedProfile"


def until(description, observe, proc=None, seconds=15):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if proc and proc.poll() is not None:
            raise RuntimeError(f"Browser exited ({proc.returncode}) waiting for {description}")
        value = observe()
        if value:
            return value
        time.sleep(.1)
    raise RuntimeError(f"Timed out waiting for {description}")


def catalog(profile):
    # A concurrent Chromium preference write briefly denies opens on Windows.
    # Every successful assertion also requires a positive retained profile.
    raw = read(profile / "Local State")
    if raw is None:
        return {}
    return json.loads(raw).get("profile", {}).get("info_cache", {})


class Browser:
    def __init__(self, proc, profile, ws, desktop, launch_title):
        self.launch_title = launch_title
        self.proc, self.profile, self.ws, self.desktop = proc, profile, ws, desktop
        self.seq = 0
        self.gpu_pid = None

    def cdp(self, method, *, session=None, **params):
        self.seq += 1
        packet = {"id": self.seq, "method": method, "params": params}
        if session is not None:
            packet["sessionId"] = session
        self.ws.send(json.dumps(packet))
        while True:
            response = json.loads(self.ws.recv())
            if response.get("method") == "Target.targetCrashed":
                raise RuntimeError(f"Chromium target crashed: {response}")
            if response.get("id") == self.seq:
                return response["result"]

    def check(self, stage):
        roles = {p["type"].lower(): p["id"] for p in self.cdp("SystemInfo.getProcessInfo")["processInfo"]}
        if self.proc.poll() is not None or roles.get("browser") != self.proc.pid:
            raise RuntimeError(f"{stage}: browser process identity changed")
        if not all(roles.get(role, 0) > 0 for role in ("gpu", "renderer")):
            raise RuntimeError(f"{stage}: incomplete live Chromium process tree {roles}")
        if self.gpu_pid and roles["gpu"] != self.gpu_pid:
            raise RuntimeError(f"{stage}: GPU process restarted")
        self.gpu_pid = roles["gpu"]
        no_dumps(self.profile)
        print(stage, roles, flush=True)

    def control(self, label):
        def unique():
            matches = self.desktop.find(label)
            if len(matches) > 1:
                raise RuntimeError(f"Ambiguous visible native control: {label}")
            return matches[0] if matches else None
        return until(label, unique, self.proc)

    def click(self, label):
        self.desktop.click(self.control(label))

    def fill(self, label, value):
        self.desktop.fill(self.control(label), value)
        def entered():
            matches = self.desktop.find(label)
            return len(matches) == 1 and self.desktop.field_value(matches[0]) == value
        until("exact value in " + label, entered, self.proc)

    def open_settings(self):
        if sys.platform == "win32":
            # A newly activated Profile can have focus in its web contents.
            # Use the native sidebar rather than sending a shortcut to that page.
            self.click("Zan Menu")
            self.click("Settings")
        else:
            self.desktop.settings()

    def settings(self):
        self.open_settings()
        self.fill("Filter Settings", "Profiles")
        self.control("New Profile Name")

    def profile_id(self, name):
        return until("persisted profile " + name,
                     lambda: next((k for k, v in catalog(self.profile).items()
                                   if v.get("name") == name), None), self.proc)


def case_create(browser):
    browser.fill("New Profile Name", NAME)
    browser.click("Add Profile")
    browser.control("Rename Profile " + NAME)
    profile_id = browser.profile_id(NAME)
    browser.check("create")
    return profile_id


def switch_rename_editor(browser, original, second):
    browser.click("Rename Profile " + NAME)
    browser.fill("Rename Profile", "Unsaved draft")
    print("Secondary Profile draft open; moving to active Profile", flush=True)
    browser.click("Rename Profile " + original)

    def transferred():
        # Both rows use the same field label. The old row releases it before
        # the new one opens on the next signal flush.
        find = browser.desktop.find
        if len(find("Save Rename Profile " + original)) != 1 or find("Save Rename Profile " + NAME):
            return False
        fields = find("Rename Profile")
        return len(fields) == 1 and browser.desktop.field_value(fields[0]) == original

    until("one rename editor showing the active Profile's own name", transferred, browser.proc)
    changed = "HandoffHome"
    browser.fill("Rename Profile", changed)
    browser.click("Save Rename Profile " + original)
    if browser.profile_id(changed) != "Default" or browser.profile_id(NAME) != second:
        raise AssertionError("Editor handoff wrote a different Profile")
    browser.check("editor moved to active Profile; both persisted identities verified")
    return changed


def case_rename(browser, profile_id):
    browser.click("Rename Profile " + NAME)
    browser.fill("Rename Profile", RENAMED)
    browser.click("Save Rename Profile " + NAME)
    browser.control("Switch to Profile " + RENAMED)
    if browser.profile_id(RENAMED) != profile_id:
        raise RuntimeError("Rename changed the persisted profile identity")
    browser.check("rename")


def check_active_profile_path(browser, expected_id):
    # Ask the native Settings surface to open Chromium's own settings tab.
    # Observe that exact page's Profile Path as reported by Chromium itself.
    def settings_targets():
        return [t["targetId"] for t in browser.cdp("Target.getTargets")["targetInfos"]
                if t["type"] == "page" and t["url"].startswith("chrome://settings/")]

    if settings_targets():
        raise RuntimeError("Unexpected existing settings tab in the fixture")
    browser.fill("Filter Settings", "Chromium")
    browser.click("Open Passwords & Privacy in Chromium Settings")
    target, = until("Chromium settings tab opened from the active Profile", settings_targets, browser.proc)
    session = browser.cdp("Target.attachToTarget", targetId=target, flatten=True)["sessionId"]
    browser.cdp("Page.navigate", session=session, url="chrome://version/")
    def path_from_chromium():
        reply = browser.cdp("Runtime.evaluate", session=session, returnByValue=True,
                            expression="document.getElementById('profile_path')?.textContent?.trim()")
        return reply["result"].get("value")

    actual = Path(until("Chromium Profile Path", path_from_chromium, browser.proc))
    if actual.resolve() != (browser.profile / expected_id).resolve():
        raise AssertionError(f"Expected {expected_id}, Chromium reported {actual.name}")
    print("Switched Profile Path verified:", actual.name, flush=True)
    # Closing a member's last tab can activate the host Profile. Keep the
    # observed page alive until the disposable browser exits.
    browser.cdp("Target.detachFromTarget", sessionId=session)
    browser.settings()
    return target


def case_switch(browser, original):
    for target, previous in ((RENAMED, original), (original, RENAMED)):
        switch = "Switch to Profile " + target
        browser.click(switch)
        # Activating the other Chromium window can dismiss the Settings surface.
        until("switch action left the old profile", lambda: not browser.desktop.find(switch), browser.proc)
        if not browser.desktop.find("Filter Settings"):
            browser.settings()
        browser.control("Switch to Profile " + previous)
        if browser.desktop.find(switch):
            raise RuntimeError("Target profile still offers Switch after it became active")
        check_active_profile_path(browser, browser.profile_id(target))
    browser.check("switch")


def case_delete(browser, profile_id):
    if browser.profile_id(RENAMED) != profile_id:
        raise RuntimeError("Renamed profile did not survive restart")
    for action in ("Delete Profile ", "Confirm Delete Profile "):
        control = browser.control(action + RENAMED)
        if sys.platform == "win32":
            # Settings rows can scroll when a different Profile is active after
            # relaunch. Activate the named UIA button even if it is clipped.
            control.iface_invoke.Invoke()
        else:
            browser.desktop.click(control)
    def removed():
        profiles = catalog(browser.profile)
        return ("Default" in profiles and profile_id not in profiles
                and not browser.desktop.find("Rename Profile " + RENAMED))
    until("profile removed from UI and disk", removed, browser.proc)
    browser.check("delete")


@contextmanager
def launch(exe, profile, lib, *, search_base=None, profile_id=None, title="Profile smoke"):
    if sys.platform == "darwin":
        from mac import DesktopInput
    else:
        from windows import DesktopInput
    endpoint = profile / "DevToolsActivePort"
    endpoint.unlink(missing_ok=True)
    args = [exe, "--user-data-dir=" + str(profile), "--remote-debugging-port=0",
            "--lang=en-US", "--force-renderer-accessibility", "--no-first-run", "--no-default-browser-check",
            "--window-size=1000,760"]
    if sys.platform == "win32":
        args.extend(["--use-angle=d3d11-warp", "--ignore-gpu-blocklist"])
    else:
        args.append("--use-mock-keychain")
    if search_base:
        args.extend(["--google-base-url=" + search_base, "--no-proxy-server",
                     "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1"])
    if lib:
        args.append("--zan-invar-lib=" + str(lib))
    if profile_id is not None:
        args.append("--profile-directory=" + profile_id)
    with subprocess.Popen([*args, layout.probe_url(title)], env=environment(profile)) as proc:
        ws = None
        browser = None
        failed = True
        try:
            def address():
                lines = (read(endpoint) or "").splitlines()
                return lines[:2] if len(lines) >= 2 else None
            port, route = until("DevToolsActivePort", address, proc)
            ws = websocket.create_connection(f"ws://127.0.0.1:{port}{route}",
                                             timeout=8, suppress_origin=True)
            verify_handler(proc.pid, profile)
            browser = Browser(proc, profile, ws, DesktopInput(proc.pid), title)
            browser.cdp("Target.setDiscoverTargets", discover=True)
            version = browser.cdp("Browser.getVersion")["product"].split("/")[-1]
            if version != Path("engine/VERSION").read_text().strip():
                raise RuntimeError(f"Unexpected Chromium version: {version}")
            # A saved top toolbar replaces the sidebar address button.
            browser.control("Create New" if profile_id else "Address Bar")
            browser.check("startup")
            yield browser
            browser.cdp("Browser.close")
            if proc.wait(timeout=12) != 0:
                raise RuntimeError("Unclean shutdown")
            failed = False
        finally:
            def fixture():
                if failed:
                    print("Persisted fixture profiles at failure:",
                          {k: v.get("name") for k, v in catalog(profile).items()}, flush=True)

            def controls():
                if failed and proc.poll() is None and sys.platform == "win32" and browser:
                    print("Visible native controls:", browser.desktop.labels(), flush=True)

            def end():
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=5)

            def dumps():
                time.sleep(WIND_DOWN)
                no_dumps(profile)

            # One closing sequence for every exit, with the dump check last.
            settle(failed, fixture, controls, lambda: ws and ws.close(), end, dumps)


def mac_executable(app):
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    return app / "Contents/MacOS" / info["CFBundleExecutable"]


def check_member_pages(browser, host_target, active_target):
    targets = browser.cdp("Target.getTargets")["targetInfos"]
    if layout.probe_target(browser, targets) != host_target or active_target == host_target:
        raise AssertionError("Expected the original host page and a separate member page")
    if not any(t["type"] == "page" and t["targetId"] == active_target and t["url"] == "chrome://version/"
               for t in targets):
        raise AssertionError("The verified member page disappeared")


def member_case(start, profile, until):
    with start(profile_id="Default", title="Standalone A") as browser:
        browser.settings()
        original = until("original profile name",
                         lambda: catalog(profile).get("Default", {}).get("name"), browser.proc)
        member_id = case_create(browser)
        browser.fill("Filter Settings", "Toolbar")
        layout.set_toolbar(browser, until, True)
        layout.open_layout(browser)
        layout.set_toolbar(browser, until, False)
    with start(profile_id=member_id, title="Standalone B") as browser:
        layout.open_layout(browser)
        layout.set_toolbar(browser, until, True)
    with start(profile_id="Default", title="Route A") as browser:
        layout.open_layout(browser)
        layout.toolbar(browser, until, False)
        layout.native_toolbar(browser, until, False)
        host_target = layout.probe_target(browser)
        for name, previous, shown in ((NAME, original, True), (original, NAME, False)):
            browser.settings()
            switch = "Switch to Profile " + name
            browser.click(switch)
            until("Profile switch", lambda: not browser.desktop.find(switch), browser.proc)
            if not browser.desktop.find("Filter Settings"):
                browser.settings()
            browser.control("Switch to Profile " + previous)
            active_target = check_active_profile_path(browser, member_id if shown else "Default")
            if shown:
                check_member_pages(browser, host_target, active_target)
            browser.fill("Filter Settings", "Toolbar")
            actual = layout.switch_value(browser, until, layout.TOOLBAR, "Shown", "Hidden")
            if actual != shown:
                raise AssertionError(f"active {name}: toolbar setting shown={actual}, expected {shown}")
            print(f"active {name}: toolbar setting shown={actual}, expected {shown}", flush=True)
            layout.native_toolbar(browser, until, False)
            browser.check(f"active {name}: host address hidden")


def layout_cases(exe, lib):
    for name, run_case in (
        ("restart", layout.restart_case),
        ("fullscreen", layout.fullscreen_case),
        ("member", member_case),
    ):
        began = time.monotonic()
        print(f"Starting layout case: {name}", flush=True)
        try:
            with scratch("zan-layout-" + name + "-") as profile:
                def start(profile_id="Default", title="Profile smoke"):
                    return launch(exe, profile, lib, profile_id=profile_id, title=title)
                run_case(start, profile, until)
        except Exception as error:
            print(f"Layout case {name} failed: {error}", flush=True)
            raise
        finally:
            print(f"Layout case {name} took {time.monotonic() - began:.1f}s", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--suite", choices=("profiles", "layout"), default="profiles")
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--ui", type=Path)
    parser.add_argument("--manifest", type=Path, default=Path("engine-manifest.json"))
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text())
    version = manifest["engineVersion"]
    if tuple(map(int, version.split("-")[0].split("."))) < (0, 4, 5):
        sys.exit("Profile gate requires the candidate engine with the profile fix (0.4.5 or later)")
    exe = args.exe
    if exe is None:
        if sys.platform == "darwin":
            app, = (Path(".engine") / version / "darwin-arm64").glob("*.app")
            exe = mac_executable(app)
        else:
            exe, = (Path(".engine") / version / "win32-x64").rglob("chrome.exe")
    elif exe.suffix == ".app":
        exe = mac_executable(exe)
    exe = exe.resolve(strict=True)
    lib = args.ui.resolve(strict=True) if args.ui else None
    packaged_lib = (exe.parents[1] / "Resources/libzan_invar_shell.dylib" if sys.platform == "darwin"
                    else exe.with_name("zan_invar_shell.dll"))
    print("Real Chromium", manifest["chromiumVersion"], version, exe,
          "UI SHA256", hashlib.sha256((lib or packaged_lib).read_bytes()).hexdigest(),
          flush=True)
    start = time.monotonic()
    if args.suite == "layout":
        layout_cases(exe, lib)
        print(f"Real layout gate passed in {time.monotonic() - start:.1f}s")
        return
    verify_recovery(exe, lib, until)
    with scratch("zan-search-") as profile, search_provider() as provider:
        with launch(exe, profile, lib, search_base=provider[0]) as browser:
            check_search(browser, until, provider)
            check_windows(browser, until)
    with scratch("zan-profiles-") as profile:
        with launch(exe, profile, lib) as browser:
            check_tabs(browser, until)
            browser.settings()
            original = until("original profile name",
                             lambda: catalog(profile).get("Default", {}).get("name"), browser.proc)
            created = case_create(browser)
            original = switch_rename_editor(browser, original, created)
            case_rename(browser, created)
            case_switch(browser, original)
        with launch(exe, profile, lib) as browser:
            browser.settings()
            case_delete(browser, created)
        final = catalog(profile)
        if created in final or "Default" not in final:
            raise RuntimeError("Deleted profile persisted after shutdown")
        with launch(exe, profile, lib) as browser:
            browser.settings()
            if browser.profile_id(original) != "Default" or created in catalog(profile):
                raise RuntimeError("Unexpected Profile catalog after restarting following deletion")
            browser.control("Rename Profile " + original)
            if browser.desktop.find("Rename Profile " + RENAMED):
                raise RuntimeError("Deleted Profile returned in Settings after restart")
            check_active_profile_path(browser, "Default")
            browser.check("post-delete restart and surviving Profile")
    # Run the original shell mount, scoped New Tab and web navigation checks
    # against the very same binary and UI library used by the profile cases.
    subprocess.run(["node", "engine/scripts/e2e-real-engine.mjs", "--chromium-bin", str(exe),
                    "--address-panel", "--input-python", sys.executable,
                    *(["--invar-lib", str(lib)] if lib else [])], check=True)
    if lib and (output := os.getenv("GITHUB_OUTPUT")):
        with open(output, "a", encoding="utf-8") as stream:
            print(f"engine_exe={exe.as_posix()}", file=stream)
    print(f"Real profile gate passed in {time.monotonic() - start:.1f}s")


if __name__ == "__main__":
    main()
