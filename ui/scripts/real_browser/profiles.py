"""Exercise Settings on the candidate browser in an isolated user-data directory."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import plistlib
from pathlib import Path
import subprocess
import sys
import tempfile
import time

import websocket

from mute_study import exercise

from crashpad import environment, no_dumps, verify_handler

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
    state = profile / "Local State"
    try:
        raw = state.read_text(encoding="utf8")
    except FileNotFoundError:
        return {}
    except PermissionError as error:
        # A concurrent Chromium preference write briefly denies opens on Windows.
        # Every successful assertion also requires a positive retained profile.
        if sys.platform != "win32" or getattr(error, "winerror", None) not in (None, 5, 32, 33):
            raise
        return {}
    return json.loads(raw).get("profile", {}).get("info_cache", {})


class Browser:
    def __init__(self, proc, profile, ws, desktop):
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

    def settings(self):
        if sys.platform == "win32":
            # A newly activated Profile can have focus in its web contents.
            # Use the native sidebar rather than sending a shortcut to that page.
            self.click("Zan Menu")
            self.click("Settings")
        else:
            self.desktop.settings()
        self.fill("Filter Settings", "Profiles")
        self.control("New Profile Name")

    def profile_id(self, name):
        return until("persisted profile " + name,
                     lambda: next((k for k, v in catalog(self.profile).items()
                                   if v.get("name") == name), None), self.proc)


def case_tab_context(browser):
    # Keep the original tab as a control while closing and restoring its neighbor.
    title = "Tab actions fixture"
    url = "data:text/html,<title>Tab%20actions%20fixture</title>"
    target = browser.cdp("Target.createTarget", url=url)["targetId"]

    def targets():
        return {t["targetId"]: t["url"] for t in browser.cdp("Target.getTargets")["targetInfos"]
                if t["type"] == "page"}

    baseline = set(targets()) - {target}
    if len(baseline) != 1:
        raise AssertionError(f"Expected a single control tab, got {baseline}")
    # Chromium may canonicalize the data URL. Compare its actual committed URL after restore.
    browser.control(title)
    committed = targets()[target]
    def menu(row, action):
        browser.desktop.context_menu(browser.control(row))
        item = browser.control(action)
        if sys.platform == "win32":
            item.iface_invoke.Invoke()
        else:
            browser.desktop.click(item)

    def row_y(label):
        return browser.desktop.row_point(browser.control(label))[1]

    # Drag the lower of two Today tabs before its neighbor. Compare their
    # settled screen order, then assert both Chromium targets kept their IDs.
    upper, lower = sorted(("Profile smoke", title), key=row_y)
    browser.desktop.drag(browser.desktop.row_point(browser.control(lower)),
                         browser.desktop.row_point(browser.control(upper), .22))
    until("drag changed the order of the two tab rows", lambda: row_y(lower) < row_y(upper), browser.proc)
    if set(targets()) != baseline | {target}:
        raise AssertionError("Tab identities changed on drag")
    browser.check("tabs reordered")
    menu(title, "Pin Tab")
    menu(title, "Unpin Tab")
    browser.check("tab pinned then unpinned")
    menu(title, "Mute Tab")
    menu(title, "Unmute Tab")
    browser.desktop.context_menu(browser.control(title))
    browser.control("Mute Tab")
    browser.check("tab muted then unmuted")
    browser.click("Close Tab")
    until("only control tab remains", lambda: set(targets()) == baseline, browser.proc)
    browser.check("tab closed")
    menu("Profile smoke", "Reopen Closed Tab")
    browser.control(title)
    def restored():
        current = targets()
        return (baseline <= current.keys() and len(current) == 2
                and any(value == committed for key, value in current.items() if key not in baseline))
    until("closed URL restored alongside the retained tab", restored, browser.proc)
    browser.check("tab restored")


def case_create(browser):
    browser.fill("New Profile Name", NAME)
    browser.click("Add Profile")
    browser.control("Rename Profile " + NAME)
    profile_id = browser.profile_id(NAME)
    browser.check("create")
    return profile_id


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
    browser.click("Open Chromium Settings")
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
def launch(exe, profile, lib):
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
    if lib:
        args.append("--zan-invar-lib=" + str(lib))
    env = environment(profile)
    env["ZAN_MUTE_DIAG_PATH"] = str(profile / "mute-probe.log")
    with subprocess.Popen([*args, "data:text/html,<title>Profile smoke</title>"], env=env) as proc:
        ws = None
        browser = None
        try:
            until("DevToolsActivePort", lambda: endpoint.is_file() and
                  len(endpoint.read_text().splitlines()) >= 2, proc)
            port, route = endpoint.read_text().splitlines()[:2]
            ws = websocket.create_connection(f"ws://127.0.0.1:{port}{route}",
                                             timeout=8, suppress_origin=True)
            verify_handler(proc.pid, profile)
            browser = Browser(proc, profile, ws, DesktopInput(proc.pid))
            browser.cdp("Target.setDiscoverTargets", discover=True)
            version = browser.cdp("Browser.getVersion")["product"].split("/")[-1]
            if version != Path("engine/VERSION").read_text().strip():
                raise RuntimeError(f"Unexpected Chromium version: {version}")
            browser.control("Address Bar")
            browser.check("startup")
            yield browser
            browser.cdp("Browser.close")
            if proc.wait(timeout=12) != 0:
                raise RuntimeError("Unclean shutdown")
            no_dumps(profile)
        except Exception:
            print("Persisted fixture profiles at failure:",
                  {k: v.get("name") for k, v in catalog(profile).items()}, flush=True)
            if proc.poll() is None and sys.platform == "win32" and browser:
                print("Visible native controls:", browser.desktop.labels(), flush=True)
            no_dumps(profile)
            raise
        finally:
            if ws:
                ws.close()
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)


def mac_executable(app):
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    return app / "Contents/MacOS" / info["CFBundleExecutable"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--ui", type=Path)
    parser.add_argument("--manifest", type=Path, default=Path("engine-manifest.json"))
    parser.add_argument("--mute-study", action="store_true")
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
    if args.mute_study:
        results = []
        for playing in (False, True):
            try:
                with tempfile.TemporaryDirectory(prefix="zan-mute-") as directory:
                    with launch(exe, Path(directory), lib) as browser:
                        results.append(exercise(browser, playing, until))
            except Exception as error:
                print("Fixture failed:", playing, repr(error), flush=True)
                results.append("incomplete")
        if results != ["Unmute Tab", "Unmute Tab"]:
            raise AssertionError(f"Silent and audible menus immediately after mute: {results}")
        return
    start = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="zan-profiles-") as directory:
        profile = Path(directory)
        with launch(exe, profile, lib) as browser:
            case_tab_context(browser)
            browser.settings()
            original = until("original profile name",
                             lambda: catalog(profile).get("Default", {}).get("name"), browser.proc)
            created = case_create(browser)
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
    print(f"Real profile gate passed in {time.monotonic() - start:.1f}s")


if __name__ == "__main__":
    main()
