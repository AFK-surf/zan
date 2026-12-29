"""Real-browser Air Traffic Control (ATC) external link routing verification (#1616).

Runs end-to-end against a real browser window launched without disqualifying
automation/CDP flags (`HasDisqualifyingAtcSwitch`).
"""
import json
from pathlib import Path
import subprocess
import sys

import layout
import tabs
from userdata import scratch, settle

DEFAULT_SPACE = ("s-default", "DefaultSpace")
TARGET_SPACE = ("s-work", "WorkSpace")
ATC_ROUTE_PATH = "atc-work"
ATC_TARGET_TITLE = "ATC Routed Target"


def seed_atc_profile(
    profile,
    *,
    default_space=DEFAULT_SPACE,
    target_space=TARGET_SPACE,
    pattern="/" + ATC_ROUTE_PATH,
):
    """Seed <profile>/Zan/global.json with two spaces and an ATC rule routing `pattern` to `target_space`."""
    zan_dir = Path(profile) / "Zan"
    zan_dir.mkdir(parents=True, exist_ok=True)
    theme = {
        "points": [{"x": 0.5, "y": 0.5, "color": "#4F86F7"}],
        "mode": "auto",
        "grain": 0.0,
        "intensity": 0.5,
    }
    payload = {
        "spaces": [
            {"id": default_space[0], "name": default_space[1], "profileId": "Default", "theme": theme},
            {"id": target_space[0], "name": target_space[1], "profileId": "Default", "theme": theme},
        ],
        "atcRules": [
            {
                "id": "rule-atc-work",
                "targetSpaceId": target_space[0],
                "targetSpaceName": target_space[1],
                "enabled": True,
                "matchType": "contains",
                "pattern": pattern,
            }
        ],
    }
    (zan_dir / "global.json").write_text(json.dumps(payload), encoding="utf8")
    return zan_dir / "global.json"


def _dispatch_external_url(exe, profile, url, *, platform=None):
    """Deliver `url` via the OS external-link path without any disqualifying ATC CLI switches."""
    plat = platform or sys.platform
    exe_path = Path(exe)
    if plat == "darwin":
        app_bundle = next((p for p in exe_path.parents if p.suffix == ".app"), None)
        if app_bundle is None:
            raise RuntimeError(f"Cannot locate .app bundle for macOS external URL dispatch: {exe_path}")
        subprocess.run(["open", "-a", str(app_bundle), url], check=True, timeout=15)
    else:
        subprocess.run(
            [str(exe_path), "--user-data-dir=" + str(profile), url],
            check=True,
            timeout=15,
        )


def _control_present(desktop, label, control_type):
    return len(tabs.find_control(desktop, label, control_type)) == 1


def _terminate_process(proc):
    if proc is None or proc.poll() is not None:
        return
    proc.kill()
    proc.wait(timeout=5)


def run_atc_routing(
    exe,
    lib,
    wait,
    base,
    *,
    platform=None,
    _deps=None,
):
    """Run real-window ATC external link routing."""
    _ = lib
    plat = platform or sys.platform

    if _deps is not None:
        desktop_cls = _deps["DesktopInput"]
        environment = _deps["environment"]
        no_dumps = _deps["no_dumps"]
        verify_handler = _deps["verify_handler"]
        wind_down = _deps["wind_down"]
        popen = _deps["Popen"]
        dispatch_url = _deps["dispatch_external_url"]
        control_present = _deps["control_present"]
    else:
        if plat == "darwin":
            from mac import DesktopInput as desktop_cls
        else:
            from windows import DesktopInput as desktop_cls
        from crashpad import environment, no_dumps, verify_handler, wind_down
        popen = subprocess.Popen
        dispatch_url = lambda e, p, u: _dispatch_external_url(e, p, u, platform=plat)
        control_present = _control_present

    with scratch("zan-atc-") as profile:
        seed_atc_profile(profile)
        # Launch WITHOUT --remote-debugging-port / --enable-automation / --test-type
        # because HasDisqualifyingAtcSwitch() intentionally disables ATC under automation flags.
        args = [
            str(exe),
            "--user-data-dir=" + str(profile),
            "--lang=en-US",
            "--force-renderer-accessibility",
            "--no-first-run",
            "--zan-no-onboarding",
            "--no-default-browser-check",
            "--window-size=1000,640",
        ]
        if plat == "win32":
            args.extend(["--use-angle=d3d11-warp", "--ignore-gpu-blocklist"])
        else:
            args.append("--use-mock-keychain")
        proc = popen([*args, layout.probe_url("ATC Origin")], env=environment(profile))
        handler = None
        failed = True
        try:
            handler = verify_handler(proc.pid, profile)
            desktop = desktop_cls(proc.pid)
            wait("ATC browser sidebar ready",
                 lambda: control_present(desktop, "Address Bar", "Button"), proc, seconds=20)
            wait("ATC initial space is DefaultSpace",
                 lambda: control_present(desktop, f"Hide Pinned Tabs of {DEFAULT_SPACE[1]}", "Button"),
                 proc, seconds=15)

            dispatch_url(exe, profile, base + ATC_ROUTE_PATH)

            wait("ATC routed link switches to WorkSpace",
                 lambda: control_present(desktop, f"Hide Pinned Tabs of {TARGET_SPACE[1]}", "Button"),
                 proc, seconds=15)
            wait("ATC routed tab visible in WorkSpace",
                 lambda: control_present(desktop, ATC_TARGET_TITLE, "TabItem"),
                 proc, seconds=15)
            if control_present(desktop, f"Hide Pinned Tabs of {DEFAULT_SPACE[1]}", "Button"):
                raise AssertionError("Expected active space to be WorkSpace, not DefaultSpace")
            desktop.quit_browser()
            wait("ATC browser exited cleanly", lambda: proc.poll() is not None, None, seconds=15)
            if proc.returncode != 0:
                raise RuntimeError(f"ATC browser exited with code {proc.returncode}")
            failed = False
        finally:
            settle(
                failed,
                lambda: _terminate_process(proc),
                lambda: wind_down(handler, profile),
                lambda: no_dumps(profile),
            )
    return "passed"
