"""Exercise Settings on the candidate browser in an isolated user-data directory."""
import argparse
from contextlib import ExitStack, contextmanager, nullcontext
import hashlib
import json
import os
import plistlib
from pathlib import Path
import signal
import subprocess
import sys
import time
import traceback

import websocket

import app_menu
import e2e_checks
import extensions
import favorites
import frame_intervals
import layout
import mac_candidate
import win_candidate
from address_search import (
    _requires_sidebar_space_scroll,
    check_search,
    search_provider,
)
from crashpad import environment, no_dumps, reap_stale_handlers, verify_handler, wind_down
from session_recovery import recovery_session
from runtime_inventory import ActionTrace
from window_actions import exercise as check_windows
from userdata import read, scratch, settle
from sidebar_navigation import exercise as check_navigation, only_page
from tabs import find_many, menu_item as tab_menu_item, open_tab_context_menu
from tabs import check_tabs, choose, find_control, find_many

TRACE = ActionTrace()
_EXECUTED_CASES = None


def timed_case(name, fn):
    t0 = time.monotonic()
    try:
        result = fn()
    finally:
        print(f"[timing] case={name} ms={(time.monotonic() - t0) * 1000:.0f}", flush=True)
    if _EXECUTED_CASES is not None:
        _EXECUTED_CASES.append(name)
    return result

_last_launch_closed_at = None
_WIN_REMOTE_MODE = "default"

NAME = "BrowserProfile"
RENAMED = "RenamedProfile"


def until(description, observe, proc=None, seconds=15):
    end = time.monotonic() + seconds
    step = 0.015
    while (now := time.monotonic()) < end:
        if proc and proc.poll() is not None:
            raise RuntimeError(f"Browser exited ({proc.returncode}) waiting for {description}")
        value = observe()
        if value:
            return value
        time.sleep(min(step, end - now))
        step = min(step * 1.5, 0.05)
    raise RuntimeError(f"Timed out waiting for {description}")


def catalog(profile):
    # A concurrent Chromium preference write briefly denies opens on Windows.
    # Every successful assertion also requires a positive retained profile.
    raw = read(profile / "Local State")
    if raw is None:
        return {}
    return json.loads(raw).get("profile", {}).get("info_cache", {})


# Chromium commits Local State on a 10s timer, and at once on a clean exit.
# The Settings rows are drawn from ProfileAttributesStorage, which updates
# Local State in memory before a created or renamed row shows. So a check that
# only needs the name on disk eventually reads it after Browser.close instead
# of waiting out the timer while the browser runs.
def names_on_disk(profile):
    """Profile names by ID in Local State, read after the browser exited cleanly."""
    names = {k: v.get("name") for k, v in until("Local State after shutdown", lambda: catalog(profile)).items()}
    if not names.get("Default"):
        raise RuntimeError(f"Default Profile missing from Local State after shutdown: {names}")
    return names


def only_id(names, name):
    """The one non-Default Profile ID with this name, when it is the only secondary Profile."""
    others = {k: v for k, v in names.items() if k != "Default"}
    if list(others.values()) != [name]:
        return None
    return next(iter(others))


def initial_profile_name(browser):
    """Default Profile's display name in Settings, without waiting 10s for the first Local State flush."""
    disk_name = catalog(browser.profile).get("Default", {}).get("name")
    if disk_name:
        return disk_name
    names = browser.desktop.rename_profile_names()
    if len(names) == 1 and names[0]:
        return names[0]
    return None


from win_uia import invoke_control, is_transient_uia_error


def _is_transient_win_uia_error(error):
    return sys.platform == "win32" and is_transient_uia_error(error)


def _rect_tuple(rect):
    return (rect.left, rect.top, rect.right, rect.bottom)


def _min_settled_settings_width(browser_w, scale):
    # Matches ui/packages/shell_ui/settings_panel.pion:922-927:
    # dlg_w = min(736, max(320, overlay_w - 32)) in DIP, scaled to physical px.
    if browser_w is None or browser_w <= 0:
        return 321
    expected_w = min(736.0 * scale, max(320.0 * scale, browser_w - 32.0 * scale))
    return int(expected_w * 0.85)


class Browser:
    def __init__(self, proc, profile, ws, desktop, launch_title):
        self.launch_title = launch_title
        self.proc, self.profile, self.ws, self.desktop = proc, profile, ws, desktop
        self.seq = 0
        self.gpu_pid = None
        self.drag_interval = None
        self.event_handlers = []
        self.discover_targets = False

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
            if "id" not in response and self.event_handlers:
                for handler in list(self.event_handlers):
                    handler(response)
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

    def control(self, label, *, sidebar=False, control_type=None):
        def unique():
            if sidebar:
                matches = self.desktop.sidebar_buttons(label)
            elif control_type is not None:
                matches = find_control(self.desktop, label, control_type)
            else:
                matches = self.desktop.find(label)
            if len(matches) > 1:
                raise RuntimeError(f"Ambiguous visible native control: {label}")
            return matches[0] if matches else None
        return until(label, unique, self.proc)

    def click(self, label, *, witness=None, invoke=False, preflight=None, before_dispatch=None, control_type=None):
        sidebar = witness is not None and witness[1] == "sidebar"
        resolve = lambda: self.control(label, sidebar=sidebar, control_type=control_type)
        control = resolve()
        TRACE.finish()
        scope = nullcontext()
        if witness and TRACE.enabled:
            case, state = witness
            role = TRACE.role(case, state, label)
            if sys.platform == "win32":
                if control.element_info.control_type != role or control.window_text() != label:
                    raise AssertionError(f"Unexpected native {role} for {label}")
            else:
                from mac import attr
                if attr(control, "AXRole") != "AX" + role or label not in (attr(control, "AXTitle"), attr(control, "AXDescription")):
                    raise AssertionError(f"Unexpected native {role} for {label}")
            scope = TRACE.input(self, case, state, role, label, until)
        # Finish CDP checks before entering the scope that samples the trace offset.
        if preflight is not None:
            preflight()
        with scope:
            if before_dispatch is not None:
                before_dispatch()
            if invoke and sys.platform == "win32":
                invoke_control(resolve, initial=control)
            elif sys.platform == "win32" and hasattr(self.desktop, "click_resolved"):
                self.desktop.click_resolved(resolve, initial=control)
            else:
                self.desktop.click(control)

    def submit(self, label, *, witness=None):
        """Give up what a name field holds by Enter (Settings has no Add button beside a name)."""
        resolve = lambda: self.control(label, control_type="Edit")
        control = resolve()
        TRACE.finish()
        scope = nullcontext()
        if witness and TRACE.enabled:
            case, state = witness
            role = TRACE.role(case, state, label, "enter")
            if sys.platform == "win32":
                if control.element_info.control_type != "Edit" or control.element_info.name != label:
                    raise AssertionError(f"Unexpected native field for {label}")
            else:
                from mac import attr
                if attr(control, "AXRole") != "AXTextField" or label not in (attr(control, "AXTitle"), attr(control, "AXDescription")):
                    raise AssertionError(f"Unexpected native field for {label}")
            scope = TRACE.input(self, case, state, role, label, until, action="enter")
        with scope:
            if sys.platform == "win32" and hasattr(self.desktop, "enter_resolved"):
                self.desktop.enter_resolved(resolve, initial=control)
            else:
                self.desktop.enter(control)

    def fill(self, label, value):
        TRACE.finish()
        if sys.platform == "win32" and hasattr(self.desktop, "fill_resolved"):
            self.desktop.fill_resolved(lambda: self.control(label, control_type="Edit"), value)
        else:
            self.desktop.fill(self.control(label, control_type="Edit"), value)
        def entered():
            try:
                matches = find_control(self.desktop, label, "Edit")
                return len(matches) == 1 and self.desktop.field_value(matches[0]) == value
            except Exception as error:
                if _is_transient_win_uia_error(error):
                    return False
                raise
        until("exact value in " + label, entered, self.proc)

    def _wait_for_settled_settings(self):
        started_at = time.monotonic()
        first_rects = None
        stable_rects = None
        stable_since = None

        def settled():
            nonlocal first_rects, stable_rects, stable_since
            try:
                found = find_many(
                    self.desktop,
                    (("Settings", "Window"), ("Filter Settings", "Edit")),
                )
                panels = found[("Settings", "Window")]
                if len(panels) > 1:
                    raise RuntimeError("Ambiguous visible native control: Settings")
                filters = found[("Filter Settings", "Edit")]
                if len(filters) > 1:
                    raise RuntimeError("Ambiguous visible native control: Filter Settings")
                if len(panels) != 1 or len(filters) != 1:
                    stable_rects = None
                    stable_since = None
                    return None
                pr = _rect_tuple(panels[0].rectangle())
                fr = _rect_tuple(filters[0].rectangle())
                pw, ph = pr[2] - pr[0], pr[3] - pr[1]
                fw, fh = fr[2] - fr[0], fr[3] - fr[1]
                if pw <= 0 or ph <= 0 or fw <= 0 or fh <= 0:
                    stable_rects = None
                    stable_since = None
                    return None
                current = (pr, fr)
                if first_rects is None:
                    first_rects = current
                inside = fr[0] >= pr[0] and fr[1] >= pr[1] and fr[2] <= pr[2] and fr[3] <= pr[3]
                metrics_fn = getattr(self.desktop, "browser_window_metrics", None)
                browser_w, scale = metrics_fn() if metrics_fn is not None else (None, 1.0)
                min_w = _min_settled_settings_width(browser_w, scale)
                if not inside or pw < min_w:
                    stable_rects = None
                    stable_since = None
                    return None
                now = time.monotonic()
                if current != stable_rects:
                    stable_rects = current
                    stable_since = now
                    return None
                if now - stable_since < 0.08:
                    return None
                if first_rects != current:
                    elapsed_ms = int((now - started_at) * 1000)
                    print(
                        f"[open-settings] settled panel={first_rects[0]}->{current[0]} "
                        f"filter={first_rects[1]}->{current[1]} ms={elapsed_ms}",
                        flush=True,
                    )
                return current
            except Exception as error:
                if _is_transient_win_uia_error(error):
                    stable_rects = None
                    stable_since = None
                    return None
                raise

        until("settled Settings panel", settled, self.proc)

    def open_settings(self):
        TRACE.finish()
        if sys.platform == "win32":
            # A newly activated Profile can have focus in its web contents.
            # Use the native sidebar rather than sending a shortcut to that page.
            # Scope to Button/MenuItem and Invoke so a tab still titled
            # "Settings" (e.g. chrome://settings/ navigating to chrome://version/)
            # cannot divert a pointer click onto another menu row ("Save Page As…").
            self.click("Zan Menu", control_type="Button")
            self.click("Settings", control_type="MenuItem", invoke=True)
            self._wait_for_settled_settings()
        else:
            self.desktop.settings()

    def settings(self, section="Profiles"):
        self.open_settings()
        self.fill("Filter Settings", section)
        self.control("New Space Name" if section == "Spaces" else "New Profile Name", control_type="Edit")

    def profile_id(self, name):
        return until("persisted profile " + name,
                     lambda: next((k for k, v in catalog(self.profile).items()
                                   if v.get("name") == name), None), self.proc)


def folders(browser):
    raw = read(browser.profile / "Zan" / "profiles" / "Default.json")
    if raw is None:
        return {}
    items = json.loads(raw).get("folders", [])
    return {item["name"]: item for item in items}


FOLDER_NAMES = ("FolderToKeep", "FolderToExercise")


def saved_folder_ids(browser):
    def snapshot():
        rows = folders(browser)
        if all(rows.get(name, {}).get("id") for name in FOLDER_NAMES):
            return {name: rows[name]["id"] for name in FOLDER_NAMES}
    return until("both saved folder IDs", snapshot, browser.proc)


def case_folders(browser):
    browser.fill("Filter Settings", "Folders")
    for name in FOLDER_NAMES:
        browser.fill("New Folder Name", name)
        browser.submit("New Folder Name")
        browser.control("Delete Folder " + name, control_type="Button")
    retained = saved_folder_ids(browser)
    if len(set(retained.values())) != 2:
        raise RuntimeError("Distinct native folders share an ID")
    browser.click("Add Active Tab to Folder FolderToExercise", control_type="Button")
    browser.click("Close Settings", control_type="Button")
    browser.control("Profile smoke", control_type="TabItem")

    def disclosure(stage, collapsed, visible):
        def changed():
            record = folders(browser).get("FolderToExercise", {})
            return (record.get("id") == retained["FolderToExercise"] and record.get("collapsed") is collapsed
                    and len(find_control(browser.desktop, "FolderToExercise", "Button")) == 1
                    and len(find_control(browser.desktop, "Profile smoke", "TabItem")) == int(visible))
        until(stage, changed, browser.proc)
        browser.check(stage)

    # A collapsed folder still shows its active child. Keep that child alive
    # and switch to a different tab in the same window to test disclosure.
    original, = favorites.pages(browser)
    window = browser.cdp("Browser.getWindowForTarget", targetId=original)["windowId"]
    browser.click("FolderToExercise", control_type="Button")
    disclosure("collapsed folder retains its active child", True, True)
    other = browser.cdp(
        "Target.createTarget",
        url="data:text/html,<title>Outside%20folder</title><div%20style='height:3000px'></div>",
    )["targetId"]
    if browser.cdp("Browser.getWindowForTarget", targetId=other)["windowId"] != window:
        raise AssertionError("Folder fixture opened in another window")
    browser.cdp("Target.activateTarget", targetId=other)
    browser.control("Outside folder", control_type="TabItem")
    session = browser.cdp("Target.attachToTarget", targetId=other, flatten=True)["sessionId"]
    def active():
        result = browser.cdp("Runtime.evaluate", session=session, returnByValue=True,
                             expression="document.visibilityState === 'visible' && document.title === 'Outside folder'")
        return result["result"].get("value") is True
    until("outside tab active", active, browser.proc)
    disclosure("collapsed folder hides its inactive child", True, False)
    if not active() or set(favorites.pages(browser)) != {original, other}:
        raise AssertionError("Folder collapse lost the original tab or the outside selection")
    browser.click("FolderToExercise", control_type="Button")
    disclosure("expanded folder restores its inactive child", False, True)
    if not active() or set(favorites.pages(browser)) != {original, other}:
        raise AssertionError("Folder disclosure changed the active tab or the tab set")
    until(
        "active page retains keyboard focus after folder toggle",
        lambda: browser.cdp(
            "Runtime.evaluate", session=session, returnByValue=True,
            expression="document.hasFocus()",
        )["result"].get("value") is True,
        browser.proc,
    )
    folder_scroll_required = _requires_sidebar_space_scroll(browser.desktop)
    print(f"[focus-check] folder_scroll_required={folder_scroll_required}", flush=True)
    if folder_scroll_required:
        browser.cdp("Runtime.evaluate", session=session, expression="window.scrollTo(0, 0)")
        if sys.platform == "darwin":
            browser.desktop.key(49)
        else:
            browser.desktop.shortcut("{SPACE}")
        until(
            "Space scrolls active page after folder toggle",
            lambda: float(browser.cdp(
                "Runtime.evaluate", session=session, returnByValue=True,
                expression="window.scrollY",
            )["result"].get("value") or 0) > 0,
            browser.proc,
        )
    browser.cdp("Target.detachFromTarget", sessionId=session)
    browser.cdp("Target.closeTarget", targetId=other)
    until("original tab alone after folder test", lambda: set(favorites.pages(browser)) == {original}, browser.proc)
    browser.settings()
    return retained


def case_delete_folder(browser, retained):
    # Settings' Folders. A folder's trash deletes nothing: its row asks again in place, as a Space's row does. The
    # row's Cancel keeps the folder, and only the row's Delete removes it, the other folder left as it was. Every
    # reading of the folders on disk is a whole one: FolderToKeep is in it by its ID, so a file that could not be
    # read (Windows holds it while Chromium writes) never stands for a folder kept or removed.
    if saved_folder_ids(browser) != retained:
        raise RuntimeError("Folder IDs did not survive a browser restart")
    browser.fill("Filter Settings", "Folders")
    trash, confirm, cancel = ("Delete Folder FolderToExercise", "Confirm Delete Folder FolderToExercise",
                              "Cancel Delete Folder")
    find = browser.desktop.find

    def press(label):
        if sys.platform == "win32":
            invoke_control(lambda: browser.control(label, control_type="Button"))
        else:
            browser.desktop.click(browser.control(label, control_type="Button"))

    def saved():
        current = folders(browser)
        return current if current.get("FolderToKeep", {}).get("id") == retained["FolderToKeep"] else None

    def exercised(current):
        return current.get("FolderToExercise", {}).get("id") == retained["FolderToExercise"]

    def kept():
        current = saved()
        return (current is not None and exercised(current)
                and len(find_control(browser.desktop, trash, "Button")) == 1
                and not find_control(browser.desktop, confirm, "Button")
                and not find_control(browser.desktop, cancel, "Button"))

    def removed():
        current = saved()
        return (current is not None and "FolderToExercise" not in current
                and len(find_control(browser.desktop, "Delete Folder FolderToKeep", "Button")) == 1
                and not find_control(browser.desktop, trash, "Button")
                and not find_control(browser.desktop, confirm, "Button")
                and not find_control(browser.desktop, cancel, "Button"))

    press(trash)
    browser.control(confirm, control_type="Button")
    if not exercised(until("folders on disk under the row's ask", saved, browser.proc)):
        raise AssertionError("Settings' Delete Folder deleted without asking in its row")
    press(cancel)
    until("folder kept by its row's Cancel", kept, browser.proc)
    browser.check("keep folder in Settings")
    press(trash)
    press(confirm)
    until("only selected folder removed from disk and Settings", removed, browser.proc)
    browser.check("folder deleted")


def case_create(browser, persisted=True):
    browser.fill("New Profile Name", NAME)
    browser.submit("New Profile Name", witness=("case_create", "settings-create"))
    browser.control("Rename Profile " + NAME, control_type="Button")
    # Without `persisted` the caller reads the new ID from disk later on.
    profile_id = browser.profile_id(NAME) if persisted else None
    browser.check("create")
    return profile_id


def switch_rename_editor(browser, original):
    browser.click("Rename Profile " + NAME, control_type="Button")
    browser.fill("Rename Profile", "Unsaved draft")
    print("Secondary Profile draft open; moving to active Profile", flush=True)
    browser.click("Rename Profile " + original, control_type="Button")

    def transferred():
        # Both rows use the same field label. The old row releases it before
        # the new one opens on the next signal flush.
        if (len(find_control(browser.desktop, "Save Rename Profile " + original, "Button")) != 1
                or find_control(browser.desktop, "Save Rename Profile " + NAME, "Button")):
            return False
        fields = find_control(browser.desktop, "Rename Profile", "Edit")
        return len(fields) == 1 and browser.desktop.field_value(fields[0]) == original

    until("one rename editor showing the active Profile's own name", transferred, browser.proc)
    changed = "HandoffHome"
    browser.fill("Rename Profile", changed)
    browser.click("Save Rename Profile " + original, control_type="Button")
    browser.control("Switch to Profile " + NAME, control_type="Button")
    browser.control("Rename Profile " + changed, control_type="Button")
    # Which Profile on disk took which name is checked after shutdown (check_profiles).
    browser.check("editor moved to active Profile")
    return changed


def case_rename(browser, profile_id):
    if profile_id == "Default":
        raise AssertionError("Rename fixture requires the newly created secondary Profile")
    browser.control("Switch to Profile " + NAME, control_type="Button")
    browser.click("Rename Profile " + NAME, control_type="Button")
    browser.fill("Rename Profile", RENAMED)
    browser.click("Save Rename Profile " + NAME, witness=("case_rename", "settings-rename-secondary"),
                  control_type="Button")
    browser.control("Switch to Profile " + RENAMED, control_type="Button")
    # The persisted identity is checked on disk later: after shutdown
    # (check_profiles), or before deletion under the action trace (case_delete).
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
    browser.click("Open Chromium Settings", control_type="Button")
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


def case_switch(browser, original, ids):
    # `ids` maps each Profile name to the ID already known for it.
    for target, previous in ((RENAMED, original), (original, RENAMED)):
        switch = "Switch to Profile " + target
        witness = ("case_switch", "settings-profiles") if target == RENAMED else None
        browser.click(switch, witness=witness, control_type="Button")
        # Activating the other Chromium window can dismiss the Settings surface.
        until("switch action left the old profile",
              lambda: not find_control(browser.desktop, switch, "Button"), browser.proc)
        if not find_control(browser.desktop, "Filter Settings", "Edit"):
            browser.settings()
        browser.control("Switch to Profile " + previous, control_type="Button")
        if find_control(browser.desktop, switch, "Button"):
            raise RuntimeError("Target profile still offers Switch after it became active")
        if not TRACE.enabled:
            check_active_profile_path(browser, ids[target])
    browser.check("switch")


def case_delete(browser, profile_id=None, *, wait_disk=True):
    if profile_id is None:
        if wait_disk:
            # Created and renamed in this same session: wait for the one Local
            # State commit that carries both, so removal below is seen on disk.
            profile_id = until("renamed secondary Profile on disk",
                               lambda: only_id({k: v.get("name") for k, v in catalog(browser.profile).items()}, RENAMED),
                               browser.proc)
    elif browser.profile_id(RENAMED) != profile_id:
        raise RuntimeError("Renamed profile identity changed before deletion")
    for action in ("Delete Profile ", "Confirm Delete Profile "):
        witness = ("case_delete", "settings-delete") if action.startswith("Confirm") else None
        browser.click(action + RENAMED, invoke=True, witness=witness, control_type="Button")
    def removed():
        if wait_disk:
            profiles = catalog(browser.profile)
            if "Default" not in profiles or profile_id in profiles:
                return False
        return (not find_control(browser.desktop, "Rename Profile " + RENAMED, "Button")
                and not find_control(browser.desktop, "Confirm Delete Profile " + RENAMED, "Button"))
    until("profile removed from UI" + (" and disk" if wait_disk else ""), removed, browser.proc)
    browser.check("delete")


def stored_spaces(browser):
    raw = read(browser.profile / "Zan" / "global.json")
    if raw is None:
        return {}
    return {s["id"]: s for s in json.loads(raw)["spaces"]}


def case_create_spaces(browser):
    browser.fill("Filter Settings", "Spaces")
    new_spaces = {}
    for name in ("MorningSpace", "AfternoonSpace", "EveningSpace"):
        browser.fill("New Space Name", name)
        browser.submit("New Space Name")
        space_id = until("saved space " + name, lambda: next(
            (key for key, item in stored_spaces(browser).items()
             if item["name"] == name and item["profileId"] == "Default"), None), browser.proc)
        new_spaces[name] = space_id
        browser.check("create space " + name)
    for name in new_spaces:
        browser.control("Delete Space " + name, control_type="Button")
    if len(set(new_spaces.values())) != 3:
        raise AssertionError("The three created spaces must have distinct IDs")
    return new_spaces


def case_switch_spaces(browser):
    # Only the inactive space exposes Switch. Make each one active in turn.
    for target, other in (("AfternoonSpace", "MorningSpace"), ("MorningSpace", "AfternoonSpace")):
        switch = "Switch to Space " + target
        browser.click(switch, control_type="Button")
        until("switch left the old space",
              lambda: not find_control(browser.desktop, switch, "Button"), browser.proc)
        if not find_control(browser.desktop, "Filter Settings", "Edit"):
            browser.settings("Spaces")
        browser.control("Switch to Space " + other, control_type="Button")
        if find_control(browser.desktop, "Switch to Space " + target, "Button"):
            raise AssertionError("Target space did not become active: " + target)
        browser.check("switch to " + target)


def case_delete_space(browser, new_spaces):
    if find_control(browser.desktop, "Filter Settings", "Edit"):
        browser.fill("Filter Settings", "Spaces")
    else:
        browser.settings("Spaces")
    restored = until("spaces after restart", lambda: stored_spaces(browser), browser.proc)
    for name, space_id in new_spaces.items():
        if restored.get(space_id, {}).get("name") != name:
            raise AssertionError("Created space did not survive restart: " + name)
        browser.control("Delete Space " + name, control_type="Button")
    actions = ("Delete Space AfternoonSpace", "Confirm Delete Space AfternoonSpace")
    for label in actions:
        if sys.platform == "win32":
            invoke_control(lambda label=label: browser.control(label, control_type="Button"))
        else:
            browser.desktop.click(browser.control(label, control_type="Button"))

    find = browser.desktop.find
    last = {}

    def removed():
        spaces = stored_spaces(browser)
        last["spaces"] = {key: item.get("name") for key, item in spaces.items()}
        last["settings"] = {
            "Filter Settings": len(find_control(browser.desktop, "Filter Settings", "Edit")),
            **{label: len(find_control(browser.desktop, label, "Button")) for label in actions},
        }
        return (last["spaces"].get(new_spaces["MorningSpace"]) == "MorningSpace"
                and new_spaces["AfternoonSpace"] not in spaces
                and last["settings"]["Filter Settings"] == 1
                and not any(last["settings"][label] for label in actions))

    def closed():
        last["closing"] = {label: len(find(label)) for label in ("Filter Settings", "Close Settings")}
        return not any(last["closing"].values())

    def sidebar_updated():
        sidebars = find("Sidebar")
        last["sidebars"] = len(sidebars)
        last["buttons"] = {}
        if len(sidebars) != 1:
            return False
        scope = (dict(roots=sidebars, role="AXButton") if sys.platform == "darwin"
                 else dict(within=sidebars[0], buttons_only=True))
        for name in ("MorningSpace", "AfternoonSpace"):
            last["buttons"][name] = len(find("Space " + name, **scope))
        return last["buttons"] == {"MorningSpace": 1, "AfternoonSpace": 0}

    try:
        until("space removed on disk and in Settings", removed, browser.proc)
        browser.click("Close Settings", control_type="Button")
        until("space Settings closed", closed, browser.proc)
        until("only MorningSpace in the sidebar", sidebar_updated, browser.proc)
    finally:
        print("Space deletion", new_spaces, last, flush=True)
    browser.check("delete space")


@contextmanager
def launch(exe, profile, lib, extension=None, *, search_base=None, profile_id=None, title="Profile smoke",
           dedicated_pgid=False, verify_residuals=False, stderr_path=None, extra_args=None,
           reap_stale_crashpad=False, require_sidebar_drag=True):
    global _last_launch_closed_at
    t_enter = time.monotonic()
    gap_ms = None if _last_launch_closed_at is None else (t_enter - _last_launch_closed_at) * 1000
    if sys.platform == "darwin":
        from mac import DesktopInput
    else:
        from windows import DesktopInput
    endpoint = profile / "DevToolsActivePort"
    endpoint.unlink(missing_ok=True)
    args = [exe, "--user-data-dir=" + str(profile), "--remote-debugging-port=0",
            "--lang=en-US", "--force-renderer-accessibility", "--no-first-run", "--zan-no-onboarding", "--no-default-browser-check",
            # Fit inside the 1024x768 macOS runner visible work area (~681-684px) so
            # AppKit does not clamp window height against Dock height fluctuations.
            "--window-size=1000,640"]
    if sys.platform == "win32":
        args.extend(["--use-angle=d3d11-warp", "--ignore-gpu-blocklist"])
    else:
        args.append("--use-mock-keychain")
    if extension:
        args.append("--load-extension=" + str(extension))
    if search_base:
        args.extend(["--google-base-url=" + search_base, "--no-proxy-server",
                     "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1"])
    if profile_id is not None:
        args.append("--profile-directory=" + profile_id)
    if extra_args:
        args.extend(extra_args)
    e2e_checks.assert_zero_zan_ui_switches(args)
    env = environment(profile)
    if TRACE.enabled:
        env["ZAN_TEST_ACTION_TRACE_FILE"] = str(profile / "native-actions.tsv")
    use_new_session = bool(dedicated_pgid and sys.platform != "win32")
    t_popen = time.monotonic()
    with ExitStack() as stack:
        stdio = {}
        if stderr_path is not None:
            log_fh = stack.enter_context(open(stderr_path, "ab"))
            stdio = {"stdout": log_fh, "stderr": subprocess.STDOUT}
        proc = stack.enter_context(subprocess.Popen(
            [*args, layout.probe_url(title)], env=env, start_new_session=use_new_session, **stdio))
        ws = None
        browser = None
        handler = None
        failed = True
        t_ready = None
        before_members = None
        try:
            def address():
                lines = (read(endpoint) or "").splitlines()
                return lines[:2] if len(lines) >= 2 else None
            port, route = until("DevToolsActivePort", address, proc)
            t_devtools = time.monotonic()
            ws = websocket.create_connection(f"ws://127.0.0.1:{port}{route}",
                                             timeout=8, suppress_origin=True)
            t_ws = time.monotonic()
            handler = verify_handler(proc.pid, profile)
            t_handler = time.monotonic()
            if sys.platform == "darwin":
                desktop = DesktopInput(proc.pid)
                win_expected_remote = False
            else:
                host_default_remote = win_candidate.host_defaults_remote(exe)
                win_expected_remote = expected_win_remote_host(
                    "default", host_default_remote, local_lib_override=lib is not None
                )
                print(
                    f"[win-host] host_default={'remote' if host_default_remote else 'missing-marker'} "
                    f"expected={'remote' if win_expected_remote else 'none'}",
                    flush=True,
                )
                desktop = DesktopInput(
                    proc.pid,
                    allow_remote=win_expected_remote,
                    require_remote=win_expected_remote,
                )
            t_desktop = time.monotonic()
            browser = Browser(proc, profile, ws, desktop, title)
            browser.stderr_path = stderr_path
            browser.cdp("Target.setDiscoverTargets", discover=True)
            browser.discover_targets = True
            version = browser.cdp("Browser.getVersion")["product"].split("/")[-1]
            if version != Path("engine/VERSION").read_text().strip():
                raise RuntimeError(f"Unexpected Chromium version: {version}")
            t_ver = time.monotonic()
            # A saved top toolbar replaces the sidebar address button.
            startup_control = "Create New" if profile_id else "Address Bar"
            try:
                browser.control(startup_control, control_type="Button")
            except RuntimeError as exc:
                if (sys.platform == "win32" and win_expected_remote
                        and not browser.desktop.has_remote_root()
                        and "Timed out waiting for" in str(exc)):
                    raise RuntimeError(
                        f"Remote GPU UI host did not expose any ZanRemoteInputViewWin UIA root ({exc})"
                    ) from exc
                raise
            if sys.platform == "win32" and win_expected_remote and not browser.desktop.has_remote_root():
                raise RuntimeError(
                    "Remote GPU UI host did not expose any ZanRemoteInputViewWin UIA root"
                )
            t_ctrl = time.monotonic()
            # Ensure the newly launched window owns foreground focus before
            # foreground-scoped sidebar interactions (AXFrontmost / GetForegroundWindow).
            until("foreground " + startup_control,
                  lambda: (browser.desktop.focus() or True) and browser.desktop.sidebar_buttons(startup_control),
                  proc)
            t_fg = time.monotonic()
            browser.check("startup")
            t_ready = time.monotonic()
            gap_str = "none" if gap_ms is None else f"{gap_ms:.0f}ms"
            print(
                f"[timing] launch {profile.parent.name if profile.name == 'user-data' else profile.name} "
                f"title={title!r} gap={gap_str} prep={(t_popen - t_enter) * 1000:.0f}ms "
                f"devtools={(t_devtools - t_popen) * 1000:.0f}ms ws={(t_ws - t_devtools) * 1000:.0f}ms "
                f"handler={(t_handler - t_ws) * 1000:.0f}ms desktop={(t_desktop - t_handler) * 1000:.0f}ms "
                f"cdp_ver={(t_ver - t_desktop) * 1000:.0f}ms ctrl={(t_ctrl - t_ver) * 1000:.0f}ms "
                f"fg={(t_fg - t_ctrl) * 1000:.0f}ms check={(t_ready - t_fg) * 1000:.0f}ms "
                f"total_ready={(t_ready - t_enter) * 1000:.0f}ms",
                flush=True,
            )
            yield browser
            if verify_residuals:
                before_members = e2e_checks.capture_process_tree(proc.pid, dedicated_pgid=use_new_session)
            t_close_start = time.monotonic()
            browser.cdp("Browser.close")
            if proc.wait(timeout=12) != 0:
                raise RuntimeError("Unclean shutdown")
            t_proc_done = time.monotonic()
            failed = False
        finally:
            t_fin = time.monotonic()
            close_ms = {}
            if t_ready is not None and not failed:
                close_ms["live"] = (t_close_start - t_ready) * 1000
                close_ms["browser_close"] = (t_proc_done - t_close_start) * 1000

            def timed(label, fn):
                def run():
                    t0 = time.monotonic()
                    try:
                        fn()
                    finally:
                        close_ms[label] = (time.monotonic() - t0) * 1000
                return run

            def fixture():
                if failed:
                    print("Persisted fixture profiles at failure:",
                          {k: v.get("name") for k, v in catalog(profile).items()}, flush=True)

            def controls():
                if failed and proc.poll() is None and browser:
                    if sys.platform == "win32":
                        print("Visible native controls:", browser.desktop.labels(), flush=True)
                    else:
                        print("macOS AX diagnostics:", browser.desktop.diagnostics(), flush=True)

            def end():
                if proc.poll() is None:
                    if use_new_session and proc.pid > 0 and proc.pid != os.getpgrp():
                        try:
                            os.killpg(proc.pid, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                    else:
                        proc.kill()
                    proc.wait(timeout=5)

            def residuals():
                if not failed and before_members is not None:
                    e2e_checks.wait_no_residuals(before_members, profile)

            def dumps():
                no_dumps(profile)
                if sys.platform == "darwin" and browser is not None:
                    frame_intervals.check(profile, browser.drag_interval if TRACE.enabled else None,
                                          require_drag=TRACE.enabled and not failed and require_sidebar_drag)

            def reap_crashpad():
                if reap_stale_crashpad and not verify_residuals and sys.platform == "win32":
                    reap_stale_handlers(handler, profile)

            # One closing sequence for every exit, with the dump check after residuals,
            # followed by opt-in Windows-only stale Crashpad cleanup when residuals gate is off.
            try:
                settle(failed, fixture, controls, timed("ws_close", lambda: ws and ws.close()),
                       timed("end", end), timed("wind_down", lambda: wind_down(handler, profile)),
                       timed("residuals", residuals), timed("dumps", dumps),
                       timed("reap_crashpad", reap_crashpad))
            finally:
                t_closed = time.monotonic()
                _last_launch_closed_at = t_closed
                parts = " ".join(f"{k}={v:.0f}ms" for k, v in close_ms.items())
                print(
                    f"[timing] close {profile.parent.name if profile.name == 'user-data' else profile.name} "
                    f"title={title!r} {parts} settle={(t_closed - t_fin) * 1000:.0f}ms",
                    flush=True,
                )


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
        case_create(browser, persisted=False)
        browser.fill("Filter Settings", "Toolbar")
        layout.set_toolbar(browser, until, True)
        layout.open_layout(browser)
        layout.set_toolbar(browser, until, False)
    names = names_on_disk(profile)
    original, member_id = names["Default"], only_id(names, NAME)
    if member_id is None:
        raise RuntimeError(f"Expected one created Profile {NAME} on disk after shutdown: {names}")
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
            prev_switch = "Switch to Profile " + previous
            browser.click(switch, control_type="Button")
            post_switch = {"filter": False, "previous": False}

            def switched():
                found = find_many(
                    browser.desktop,
                    ((switch, "Button"), ("Filter Settings", "Edit"), (prev_switch, "Button")),
                )
                if found[(switch, "Button")]:
                    return False
                prev_matches = found[(prev_switch, "Button")]
                if len(prev_matches) > 1:
                    raise RuntimeError(f"Ambiguous visible native control: {prev_switch}")
                post_switch["filter"] = bool(found[("Filter Settings", "Edit")])
                post_switch["previous"] = len(prev_matches) == 1
                return True

            until("Profile switch", switched, browser.proc)
            if not post_switch["filter"]:
                browser.settings()
                browser.control(prev_switch, control_type="Button")
            elif not post_switch["previous"]:
                browser.control(prev_switch, control_type="Button")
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
        ("private_right_pref_ignored", layout.private_right_pref_ignored_case),
    ):
        began = time.monotonic()
        print(f"Starting layout case: {name}", flush=True)
        try:
            with scratch("zan-layout-" + name + "-") as profile:
                def start(profile_id="Default", title="Profile smoke", extra_args=None):
                    return launch(exe, profile, lib, profile_id=profile_id, title=title, extra_args=extra_args)
                timed_case(f"layout.{name}", lambda: run_case(start, profile, until))
        except Exception as error:
            print(f"Layout case {name} failed: {error}", flush=True)
            raise
        finally:
            print(f"Layout case {name} took {time.monotonic() - began:.1f}s", flush=True)


def case_space_icon_menu(browser, name, space_id, shown):
    # A Space's icon in the sidebar's foot, the window on another Space (`shown`): a secondary press on it opens
    # that Space's menu, all its rows there, and picks no Space. Its Delete Space asks about that Space in the
    # window's dialog from where the window is, and the dialog's Cancel keeps the Space. Each step counts after the
    # one before it alone: the menu after this step's own secondary press, the dialog (which names its Space) after
    # one press on that menu's row, the window on `shown` each time.
    here = "Hide Pinned Tabs of " + shown
    browser.desktop.click(browser.control("Space " + shown, sidebar=True))
    browser.control(here, control_type="Button")
    confirm, cancel = "Confirm Delete Space " + name, "Cancel Delete Space"
    # (Rename… and Change Icon… are there on a host that gives the sidebar the keys, `focusSidebarV1`)
    menu = {"Delete Space": 1, here: 1}
    last = {"menus": 0, "pressed": False}
    asked_at = 0.0

    def seen(labels):
        return {label: len(find_control(browser.desktop, label, "Button")) for label in labels}

    def asked():
        nonlocal asked_at
        last["dialog"] = seen((confirm, cancel, here))
        if last["pressed"]:
            return last["dialog"] == {confirm: 1, cancel: 1, here: 1}
        if last["dialog"][confirm]:
            raise AssertionError("The Delete Space dialog came with no press on the menu's row")
        rows = seen(menu)
        if rows["Delete Space"]:
            # (only that Space's menu, asked for here, is pressed, and once, on its row found anew: the window's
            # own menu, one still closing beside it, or one up before the icon was asked is waited out)
            last["rows"] = rows
            row = find_control(browser.desktop, "Delete Space", "Button")
            if last["menus"] and rows == menu and len(row) == 1:
                browser.desktop.click(row[0])
                last["pressed"] = True
        elif time.monotonic() - asked_at >= .4 and len(icon := browser.desktop.sidebar_buttons("Space " + name)) == 1:
            browser.desktop.context_menu(icon[0])
            last["menus"] += 1
            asked_at = time.monotonic()
        return False

    def kept():
        last["after"] = seen((confirm, cancel, here))
        return last["after"] == {confirm: 0, cancel: 0, here: 1} and space_id in stored_spaces(browser)

    try:
        until("Delete Space dialog for " + name + " from its icon", asked, browser.proc)
        if space_id not in stored_spaces(browser):
            raise AssertionError("The icon's menu deleted its Space without the dialog")
        browser.desktop.click(browser.control(cancel, control_type="Button"))
        until("space kept by its dialog's Cancel, the window where it was", kept, browser.proc)
    finally:
        print("Space icon menu", name, last, flush=True)
    browser.check("space menu from its icon")


def case_delete_space_menu(browser, name, space_id):
    # The Space's own menu, on the empty end of its tab list: Delete Space there asks again in the window's
    # dialog, drawn by the overlay the host opens for it, and only that dialog's Delete removes the Space.
    browser.desktop.click(browser.control("Space " + name, sidebar=True))
    settled = {"pt": None, "at": 0.0}

    def settled_tab_list():
        found = browser.desktop.find("Tabs")
        if len(found) != 1:
            settled["pt"] = None
            return None
        pt = browser.desktop.row_point(found[0], .85)
        now = time.monotonic()
        if settled["pt"] != pt:
            settled["pt"] = pt
            settled["at"] = now
            return None
        return found if now - settled["at"] >= .08 else None

    lists = until("one settled tab list", settled_tab_list, browser.proc)
    confirm = "Confirm Delete Space " + name
    last = {}

    last_menu_open = 0.0

    def asked():
        nonlocal last_menu_open
        # (the Space's switch may still be landing: ask again until the dialog names this Space)
        last["dialog"] = {label: len(find_control(browser.desktop, label, "Button"))
                          for label in (confirm, "Cancel Delete Space")}
        if last["dialog"] == {confirm: 1, "Cancel Delete Space": 1}:
            return True
        cancel = find_control(browser.desktop, "Cancel Delete Space", "Button")
        if cancel:
            browser.desktop.click(cancel[0])
            last_menu_open = 0.0
        elif delete_item := find_control(browser.desktop, "Delete Space", "Button"):
            browser.desktop.click(delete_item[0])
            last_menu_open = time.monotonic()
        elif time.monotonic() - last_menu_open >= .4:
            browser.desktop.context_menu_at(browser.desktop.row_point(lists[0], .85))
            last_menu_open = time.monotonic()
        return False

    def removed():
        last["spaces"] = {key: item.get("name") for key, item in stored_spaces(browser).items()}
        last["after"] = {label: len(browser.desktop.find(label))
                         for label in (confirm, "Cancel Delete Space", "Omnibox Suggestions")}
        return space_id not in last["spaces"] and not any(last["after"].values())

    try:
        until("Delete Space dialog for " + name, asked, browser.proc)
        if space_id not in stored_spaces(browser):
            raise AssertionError("The menu's Delete Space deleted without its dialog")
        browser.desktop.click(browser.control(confirm, control_type="Button"))
        until("space removed by its dialog", removed, browser.proc)
    finally:
        print("Space menu deletion", name, last, flush=True)
    browser.check("delete space from its menu")


MENU_FOLDER, MENU_SUBFOLDER = "MenuFolder", "MenuSubfolder"


def case_menu_folder(browser):
    # In Settings' Folders, as case_folders makes its two: the folder case_delete_folder_menu deletes from its own
    # menu, in the Space the sidebar shows.
    browser.fill("New Folder Name", MENU_FOLDER)
    browser.submit("New Folder Name")
    browser.control("Delete Folder " + MENU_FOLDER, control_type="Button")
    return until("saved folder " + MENU_FOLDER, lambda: folders(browser).get(MENU_FOLDER, {}).get("id"), browser.proc)


def case_delete_folder_menu(browser, folder_id, kept_id):
    # A folder's own menu, in the sidebar. Its Delete Folder asks again in the window's dialog, drawn by the overlay
    # the host opens for it (as the Command Bar's on a host that does not know the ask), whatever the folder holds:
    # asked once while it holds nothing, and again once New Subfolder there has given it something to lose. Cancel
    # keeps the folder, and only the dialog's Delete removes it, its subfolder with it. Every reading of the folders
    # on disk is a whole one: FolderToKeep is in it by `kept_id`, so a file that could not be read, or one emptied of
    # all its folders, never stands for a folder kept or removed.
    confirm, cancel = "Confirm Delete Folder " + MENU_FOLDER, "Cancel Delete Folder"
    find = browser.desktop.find
    last = {}

    def saved():
        rows = folders(browser)
        last["folders"] = {key: (item.get("id"), item.get("parentId")) for key, item in rows.items()}
        return rows if rows.get("FolderToKeep", {}).get("id") == kept_id else None

    def row():
        # The folder's one row among the sidebar's buttons (a tip may name the folder beside it), where it has come to
        # rest: the rows move as a creator above them closes.
        previous = None

        def settled():
            nonlocal previous
            sidebars = find("Sidebar")
            rows = []
            if len(sidebars) == 1:
                rows = find(MENU_FOLDER, **(dict(roots=sidebars, role="AXButton") if sys.platform == "darwin"
                                            else dict(within=sidebars[0], buttons_only=True)))
            point = browser.desktop.row_point(rows[0]) if len(rows) == 1 else None
            stable = point is not None and point == previous
            previous = point
            return rows[0] if stable else None
        return until(MENU_FOLDER + " row at rest", settled, browser.proc)

    def menu(action):
        browser.desktop.context_menu(row())
        choose(browser, until, action + " " + MENU_FOLDER)

    def pair(rows, subfolder_id):
        # Whether the folder is there as it was made, and its subfolder with it (None: before it has one).
        if rows.get(MENU_FOLDER, {}).get("id") != folder_id:
            return False
        if subfolder_id is None:
            return MENU_SUBFOLDER not in rows
        child = rows.get(MENU_SUBFOLDER, {})
        return child.get("id") == subfolder_id and child.get("parentId") == folder_id

    def ask_and_cancel(subfolder_id, holding):
        menu("Delete Folder")
        browser.control(confirm, control_type="Button")
        if not pair(until("folders on disk under the dialog", saved, browser.proc), subfolder_id):
            raise AssertionError("The menu's Delete Folder deleted without its dialog, the folder holding " + holding)
        browser.desktop.click(browser.control(cancel, control_type="Button"))
        until("folder holding " + holding + " kept by its dialog's Cancel", answered(True, subfolder_id), browser.proc)

    def answered(kept, subfolder_id):
        def settled():
            rows = saved()
            last["after"] = {label: len(find(label)) for label in (confirm, cancel, "Omnibox Suggestions")}
            if rows is None or any(last["after"].values()):
                return False
            if kept:
                return pair(rows, subfolder_id)
            return (MENU_FOLDER not in rows and MENU_SUBFOLDER not in rows
                    and not {folder_id, subfolder_id} & {item.get("id") for item in rows.values()})
        return settled

    try:
        ask_and_cancel(None, "nothing")
        browser.check("keep an empty folder from its menu")
        menu("New Subfolder in")
        browser.fill("New Folder Name", MENU_SUBFOLDER)
        browser.submit("New Folder Name")

        def subfolder():
            child = (saved() or {}).get(MENU_SUBFOLDER, {})
            return child.get("parentId") == folder_id and not find("New Folder Name") and child.get("id")
        subfolder_id = until("subfolder saved in " + MENU_FOLDER + " and its creator closed", subfolder, browser.proc)
        ask_and_cancel(subfolder_id, "a subfolder")
        browser.check("keep folder from its menu")
        menu("Delete Folder")
        browser.desktop.click(browser.control(confirm, control_type="Button"))
        until("folder and subfolder removed by its dialog", answered(False, subfolder_id), browser.proc)
    finally:
        print("Folder menu deletion", MENU_FOLDER, last, flush=True)
    browser.check("delete folder from its menu")


def check_sidebar_actions(exe, lib):
    # Profile path verification leaves member windows alive. Keep this single-window
    # fixture independent of both that session and the loopback search provider.
    start = time.monotonic()
    with scratch("zan-sidebar-") as directory, favorites.fixture_server() as favorite_url:
        extension = directory / "extension"
        extensions.fixture(extension)
        profile = directory / "user-data"
        profile.mkdir()
        extensions.prepare_sidebar(profile)
        with launch(exe, profile, lib, extension) as browser:
            if sys.platform == "win32":
                timed_case("sidebar.app_menu", lambda: app_menu.check_pages(browser, until))
            pinned = timed_case("sidebar.extensions_pin", lambda: extensions.pin(browser, until))
            favorite = timed_case("sidebar.favorites_save", lambda: favorites.save(browser, until, favorite_url))
            browser.settings()
            retained = timed_case("sidebar.case_folders", lambda: case_folders(browser))
            spaces = timed_case("sidebar.case_create_spaces", lambda: case_create_spaces(browser))
            timed_case("sidebar.case_switch_spaces", lambda: case_switch_spaces(browser))
        print(f"Sidebar first launch and shutdown in {time.monotonic() - start:.1f}s", flush=True)
        with launch(exe, profile, lib, extension) as browser:
            # Deleting a space closes Settings to inspect the sole sidebar.
            timed_case("sidebar.case_delete_space", lambda: case_delete_space(browser, spaces))
            timed_case(
                "sidebar.case_space_icon_menu",
                lambda: case_space_icon_menu(browser, "EveningSpace", spaces["EveningSpace"], "MorningSpace"),
            )
            timed_case(
                "sidebar.case_delete_space_menu",
                lambda: case_delete_space_menu(browser, "EveningSpace", spaces["EveningSpace"]),
            )
            browser.settings()
            timed_case("sidebar.case_delete_folder", lambda: case_delete_folder(browser, retained))
            menu_folder = timed_case("sidebar.case_menu_folder", lambda: case_menu_folder(browser))
            browser.click("Close Settings", control_type="Button")
            until("folder Settings closed", lambda: not browser.desktop.find("Filter Settings")
                  and not browser.desktop.find("Close Settings"), browser.proc)
            timed_case(
                "sidebar.case_delete_folder_menu",
                lambda: case_delete_folder_menu(browser, menu_folder, retained["FolderToKeep"]),
            )
            timed_case("sidebar.extensions_verify_and_unpin", lambda: extensions.verify_and_unpin(browser, pinned, until))
            timed_case("sidebar.favorites_reopen_and_remove", lambda: favorites.reopen_and_remove(browser, favorite, until))
        remaining = favorites.records(profile)
        if remaining is None or any(f["id"] == favorite["id"] for f in remaining):
            raise AssertionError("Favorite removal did not survive shutdown")
    print(f"Sidebar gate passed in {time.monotonic() - start:.1f}s", flush=True)


def case_drag_before(browser):
    original = only_page(browser)["targetId"]
    row2_url = layout.probe_url("Row 2")
    # Create Row 2 in the foreground so macOS does not throttle a newly spawned
    # background renderer before the data: navigation commits, then reactivate Row 1.
    target = browser.cdp("Target.createTarget", url=row2_url)["targetId"]
    session = browser.cdp("Target.attachToTarget", targetId=original, flatten=True)["sessionId"]

    def dump_diagnostics():
        pages = [(t["targetId"], t["title"], t["url"])
                 for t in browser.cdp("Target.getTargets")["targetInfos"] if t["type"] == "page"]
        print("case_drag_before diagnostics:", browser.desktop.diagnostics(), "pages:", pages, flush=True)

    def row2_committed():
        for info in browser.cdp("Target.getTargets")["targetInfos"]:
            if info["type"] == "page" and info["targetId"] == target:
                return info["title"] == "Row 2" and info["url"] == row2_url
        return False

    def row1_active():
        return browser.cdp("Runtime.evaluate", session=session,
                           expression="document.hidden")["result"].get("value") is False

    try:
        until("Row 2 target committed", row2_committed, browser.proc)
        browser.cdp("Target.activateTarget", targetId=original)
        until("Row 1 reactivated", row1_active, browser.proc)
    except Exception:
        dump_diagnostics()
        raise

    def row_if_ready(label, fraction=.5):
        matches = browser.desktop.sidebar_tabs(label)
        if len(matches) > 1:
            raise RuntimeError(f"Ambiguous visible native control: {label}")
        return browser.desktop.row_point(matches[0], fraction) if matches else None

    def row(label, fraction=.5):
        def unique():
            matches = browser.desktop.sidebar_tabs(label)
            if len(matches) > 1:
                raise RuntimeError(f"Ambiguous visible native control: {label}")
            return matches[0] if matches else None
        return browser.desktop.row_point(until(label, unique, browser.proc), fraction)

    previous = None

    def settled():
        nonlocal previous
        browser.desktop.focus()
        p2, p1 = row_if_ready("Row 2"), row_if_ready("Row 1", .15)
        if p2 is None or p1 is None:
            previous = None
            return None
        points = (p2, p1)
        ready = points == previous and points[0][1] > points[1][1]
        previous = points
        return points if ready else None

    try:
        start, end = until("inactive Row 2 below Row 1", settled, browser.proc)
    except Exception:
        dump_diagnostics()
        raise
    with TRACE.input(browser, "case_drag_before", "virtual-top", "Tab", "Row 2", until,
                     action="drag-before:Row 1"):
        if sys.platform == "darwin":
            began = browser.desktop.drag(start, end, steps=20)
        else:
            browser.desktop.drag(start, end)
    until("Row 2 moved before Row 1", lambda: row("Row 2")[1] < row("Row 1")[1], browser.proc)
    if sys.platform == "darwin":
        browser.drag_interval = (began, frame_intervals.boundary())
    if browser.cdp("Runtime.evaluate", session=session, expression="document.hidden")["result"]["value"]:
        raise AssertionError("Dragging Row 2 switched away from Row 1")
    TRACE.finish()
    browser.cdp("Target.detachFromTarget", sessionId=session)
    browser.cdp("Target.closeTarget", targetId=target)
    until("drag fixture removed", lambda: not browser.desktop.find("Row 2"), browser.proc)


def seed_compact_spaces(profile):
    zan = profile / "Zan"
    zan.mkdir(parents=True, exist_ok=True)
    theme = {
        "points": [{"x": 0.5, "y": 0.5, "color": "#4F86F7"}],
        "mode": "auto",
        "grain": 0.0,
        "intensity": 0.5,
    }
    spaces = [{"id": f"s{i}", "name": f"S{i}", "profileId": "Default", "theme": theme} for i in range(12)]
    (zan / "global.json").write_text(json.dumps({"spaces": spaces}), encoding="utf8")


def case_compact_spaces(browser):
    for i in (*range(1, 12), 0):
        browser.click(f"Space S{i}", witness=(f"case_space_s{i}", "site-controls"), invoke=True, control_type="Button")
        browser.control(f"Hide Pinned Tabs of S{i}", control_type="Button")
    browser.check("compact spaces")


def close_settings(browser, description="Settings closed"):
    browser.click("Close Settings", control_type="Button")
    until(
        description,
        lambda: not any(
            find_many(browser.desktop, (("Filter Settings", None), ("Close Settings", None))).values()
        ),
        browser.proc,
    )


def check_sidebar_settings_entries(exe, lib):
    """Exercise the persistent sidebar Settings gear in an isolated 1-Space profile.

    Default's trace profile intentionally carries 12 Spaces (seed_compact_spaces), where the
    gear yields at the default 240 DIP width. Using a fresh 1-Space profile keeps that
    compact-space regression untouched while genuinely exercising all gear trace states,
    including real 64-tab virtual-top and virtual-bottom scroll positions.
    """
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from threading import Thread

    with scratch("zan-settings-gear-") as gear_profile:
        with launch(exe, gear_profile, lib, title="Row 1", require_sidebar_drag=False) as browser:
            def menu_gone(description):
                until(
                    description,
                    lambda: not any(
                        find_many(
                            browser.desktop,
                            (("Dismiss Context Menu", None), ("Sidebar Context Menu", None)),
                        ).values()
                    ),
                    browser.proc,
                )

            def visible_tab_titles():
                return {title for title, _ in browser.desktop.tab_buttons() if title not in ("New Tab", "Clear")}

            browser.click("Settings", control_type="Button", witness=("case_sidebar_settings", "sidebar"))
            close_settings(browser, "Settings closed after sidebar gear")

            # Tab menu open: Invoke/AXPress directly targets the footer Settings button past the popup/scrim.
            open_tab_context_menu(browser, until, "Row 1", pinned=False)
            tab_menu_item(browser, until, "Duplicate Tab")
            browser.click("Settings", control_type="Button", invoke=True, witness=("case_tab_menu_settings", "tab-menu"))
            close_settings(browser, "Settings closed after tab-menu gear")
            menu_gone("tab menu dismissed after tab-menu gear")

            if sys.platform == "win32":
                browser.click("Zan Menu", control_type="Button")
                until(
                    "History menu item in Zan Menu",
                    lambda: len(find_control(browser.desktop, "History", "MenuItem")) == 1,
                    browser.proc,
                )
                browser.click("Settings", control_type="Button", invoke=True, witness=("case_app_menu_settings", "app-menu"))
                close_settings(browser, "Settings closed after app-menu gear")
                menu_gone("Zan Menu dismissed after app-menu gear")

            # Serve all 64 lightweight rows from one loopback origin so Chromium shares the renderer process.
            class RowPage(BaseHTTPRequestHandler):
                def do_GET(self):
                    parts = self.path.strip("/").split("/")
                    if len(parts) != 2 or parts[0] != "row" or not parts[1].isdigit():
                        self.send_error(404)
                        return
                    body = f"<!doctype html><title>Row {parts[1]}</title>".encode("utf8")
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)

                def log_message(self, _fmt, *_args):
                    pass

            first_id = only_page(browser)["targetId"]
            extra_ids = []
            with ThreadingHTTPServer(("127.0.0.1", 0), RowPage) as server:
                base = f"http://127.0.0.1:{server.server_address[1]}/row/"
                server.daemon_threads = True
                worker = Thread(target=server.serve_forever, args=(0.05,), daemon=True)
                worker.start()
                try:
                    session = browser.cdp("Target.attachToTarget", targetId=first_id, flatten=True)["sessionId"]
                    try:
                        browser.cdp("Page.navigate", session=session, url=base + "1")
                    finally:
                        browser.cdp("Target.detachFromTarget", sessionId=session)
                    for i in range(2, 65):
                        extra_ids.append(
                            browser.cdp("Target.createTarget", url=base + str(i), background=True)["targetId"]
                        )
                    last_id = extra_ids[-1]

                    def all_rows_titled():
                        titles = {
                            t["title"] for t in browser.cdp("Target.getTargets")["targetInfos"]
                            if t["type"] == "page"
                        }
                        return "Row 1" in titles and "Row 64" in titles

                    until("all 64 virtual list tabs committed", all_rows_titled, browser.proc)
                    until(
                        "virtual-top mounts Row 1 and recycles Row 64",
                        lambda: (t := visible_tab_titles()) and "Row 1" in t and "Row 64" not in t,
                        browser.proc,
                    )
                    browser.click("Settings", control_type="Button", witness=("case_virtual_top_settings", "virtual-top"))
                    close_settings(browser, "Settings closed after virtual-top gear")

                    browser.cdp("Target.activateTarget", targetId=last_id)
                    until(
                        "virtual-bottom mounts Row 64 and recycles Row 1",
                        lambda: (t := visible_tab_titles()) and "Row 64" in t and "Row 1" not in t,
                        browser.proc,
                    )
                    browser.click("Settings", control_type="Button", witness=("case_virtual_bottom_settings", "virtual-bottom"))
                    close_settings(browser, "Settings closed after virtual-bottom gear")
                finally:
                    for tid in extra_ids:
                        try:
                            browser.cdp("Target.closeTarget", targetId=tid)
                        except Exception:
                            pass
                    server.shutdown()
                    worker.join()


def restore_control_page(browser, target_id, title="Profile smoke"):
    url = layout.probe_url(title)
    session = browser.cdp("Target.attachToTarget", targetId=target_id, flatten=True)["sessionId"]
    try:
        browser.cdp("Page.navigate", session=session, url=url)
    finally:
        browser.cdp("Target.detachFromTarget", sessionId=session)
    until(f"control tab restored to {title}",
          lambda: (page := only_page(browser)) and page["targetId"] == target_id
          and page["title"] == title and page["url"] == url,
          browser.proc)


def check_profiles(exe, lib, *, include_multiselect=False, include_e2e=False, smoke=False):
    start = time.monotonic()
    if not TRACE.enabled and include_e2e:
        e2e_checks.verify_host_binary(exe, lib)
    with scratch("zan-profiles-") as profile:
        title = "Row 1" if TRACE.enabled else "Profile smoke"
        if TRACE.enabled:
            seed_compact_spaces(profile)
        launch_extra = (
            dict(dedicated_pgid=True, verify_residuals=True)
            if (include_e2e and not TRACE.enabled) else {}
        )
        # Overlap unclean-recovery's idle exit_type=Crashed disk flush timer with launch #1.
        with (nullcontext(None) if (TRACE.enabled or smoke) else recovery_session(exe, lib, until)) as finish_recovery:
            with (nullcontext(None) if TRACE.enabled else search_provider()) as provider:
                with launch(exe, profile, lib, search_base=None if TRACE.enabled else provider[0],
                            title=title, **launch_extra) as browser:
                    # Schedule the secondary Profile Local State write before the single-window
                    # checks so Chromium's 10s JsonPrefStore commit timer elapses in the background
                    # instead of stalling profile_id() / case_delete() later.
                    browser.settings()
                    original = until("original profile name", lambda: initial_profile_name(browser), browser.proc)
                    case_prefix = "trace" if TRACE.enabled else "profiles"
                    created = timed_case(f"{case_prefix}.case_create", lambda: case_create(browser, persisted=False))
                    if TRACE.enabled:
                        timed_case("trace.case_rename", lambda: case_rename(browser, created))
                        close_settings(browser, "Settings closed before trace cases")
                        timed_case("trace.case_drag_before", lambda: case_drag_before(browser))
                        timed_case("trace.check_navigation", lambda: check_navigation(browser, until, before_input=TRACE.finish))
                        timed_case("trace.app_menu", lambda: app_menu.check_pages(browser, until, settings=True))
                        timed_case("trace.case_compact_spaces", lambda: case_compact_spaces(browser))
                        browser.settings()
                        timed_case(
                            "trace.case_switch",
                            lambda: case_switch(browser, original, {RENAMED: created, original: "Default"}),
                        )
                        timed_case("trace.case_delete", lambda: case_delete(browser, wait_disk=False))
                    else:
                        close_settings(browser, "Settings closed before search and tab checks")
                        original_id = only_page(browser)["targetId"]
                        if include_e2e:
                            timed_case(
                                "profiles.e2e_verify_in_launch",
                                lambda: e2e_checks.verify_in_launch(
                                    browser, until, original_id,
                                    restore=lambda: restore_control_page(browser, original_id, title=title),
                                ),
                            )
                        timed_case("profiles.check_search", lambda: check_search(browser, until, provider))
                        timed_case("profiles.check_windows", lambda: check_windows(browser, until))
                        timed_case(
                            "profiles.check_navigation",
                            lambda: check_navigation(browser, until, before_input=TRACE.finish, original_id=original_id),
                        )
                        restore_control_page(browser, original_id, title=title)
                        timed_case("profiles.check_tabs", lambda: check_tabs(browser, until))
                        browser.settings()
                        created = browser.profile_id(NAME)
                        if not smoke:
                            original = timed_case(
                                "profiles.switch_rename_editor",
                                lambda: switch_rename_editor(browser, original),
                            )
                        timed_case("profiles.case_rename", lambda: case_rename(browser, created))
                        timed_case(
                            "profiles.case_switch",
                            lambda: case_switch(browser, original, {RENAMED: created, original: "Default"}),
                        )
            if finish_recovery is not None:
                timed_case("profiles.recovery_finish", finish_recovery)
        if TRACE.enabled:
            final = names_on_disk(profile)
            if set(final.keys()) != {"Default"}:
                raise RuntimeError(f"Deleted profile persisted after trace shutdown: {final}")
            timed_case("trace.settings_gear", lambda: check_sidebar_settings_entries(exe, lib))
            TRACE.check_complete()
            return
        names = names_on_disk(profile)
        if names.get("Default") != original or only_id(names, RENAMED) != created:
            raise RuntimeError(f"Editor handoff or rename wrote a different Profile: {names}")
        print("Both renamed Profiles persisted under their own IDs:", names, flush=True)
        if smoke:
            print(f"Real profile smoke gate passed in {time.monotonic() - start:.1f}s")
            return
        with launch(exe, profile, lib) as browser:
            browser.settings()
            timed_case("profiles.case_delete", lambda: case_delete(browser, created, wait_disk=False))
        final = names_on_disk(profile)
        if created in final or "Default" not in final:
            raise RuntimeError("Deleted profile persisted after shutdown")
        with launch(exe, profile, lib) as browser:
            def _post_delete_restart():
                browser.settings()
                if browser.profile_id(original) != "Default" or created in catalog(profile):
                    raise RuntimeError("Unexpected Profile catalog after restarting following deletion")
                browser.control("Rename Profile " + original, control_type="Button")
                if find_control(browser.desktop, "Rename Profile " + RENAMED, "Button"):
                    raise RuntimeError("Deleted Profile returned in Settings after restart")
                target = check_active_profile_path(browser, "Default")
                browser.check("post-delete restart and surviving Profile")
                return target

            version_target = timed_case("profiles.post_delete_restart", _post_delete_restart)
            if include_multiselect:
                def _run_multiselect():
                    import multiselect
                    ms_start = time.monotonic()
                    close_settings(browser, "Settings closed before multiselect")
                    # Earlier launches on this profile (e.g. case_switch's chrome://version/
                    # check and prior Profile smoke launches) can restore extra tabs alongside
                    # version_target. Keep one probe tab and close every other page target.
                    page_targets = [
                        t for t in browser.cdp("Target.getTargets")["targetInfos"]
                        if t["type"] == "page"
                    ]
                    if not any(t["targetId"] == version_target for t in page_targets):
                        raise RuntimeError(f"Expected version target {version_target} in {page_targets!r}")
                    probe = layout.probe_url("Profile smoke")
                    candidates = [t for t in page_targets if t["targetId"] != version_target]
                    if not candidates:
                        raise RuntimeError(f"No surviving tab besides {version_target} in {page_targets!r}")
                    host_id = next(
                        (t["targetId"] for t in candidates if t.get("url") == probe),
                        candidates[0]["targetId"],
                    )
                    extras = [t["targetId"] for t in page_targets if t["targetId"] != host_id]
                    print(
                        "[multiselect] resetting tabs keep="
                        f"{host_id} close={extras} "
                        f"before={[(t['targetId'], t.get('title'), t.get('url')) for t in page_targets]}",
                        flush=True,
                    )
                    for tid in extras:
                        closed = browser.cdp("Target.closeTarget", targetId=tid)
                        if not closed.get("success"):
                            raise RuntimeError(f"Target.closeTarget({tid}) returned {closed!r}")
                    until("single surviving tab before multiselect",
                          lambda: [t["targetId"] for t in browser.cdp("Target.getTargets")["targetInfos"]
                                   if t["type"] == "page"] == [host_id],
                          browser.proc)
                    restore_control_page(browser, host_id, title=multiselect.TITLES[0])
                    driver = (multiselect.Mac if sys.platform == "darwin" else multiselect.Windows)(browser.desktop)
                    multiselect.check(browser, driver, until, layout.probe_url)
                    print(f"[timing] multiselect ms={(time.monotonic() - ms_start) * 1000:.0f}", flush=True)

                timed_case("profiles.multiselect", _run_multiselect)
    if not include_e2e:
        # Standalone profiles runs keep invoking e2e-real-engine.mjs directly.
        e2e_start = time.monotonic()
        subprocess.run(["node", "engine/scripts/e2e-real-engine.mjs", "--chromium-bin", str(exe),
                        "--address-panel", "--input-python", sys.executable], check=True)
        print(f"[timing] e2e-real-engine ms={(time.monotonic() - e2e_start) * 1000:.0f}", flush=True)
    print(f"Real profile gate passed in {time.monotonic() - start:.1f}s")


def run_ci_phase(label, fn):
    t0 = time.monotonic()
    print(f"::group::{label}", flush=True)
    try:
        fn()
    finally:
        print(f"[timing] phase={label} ms={(time.monotonic() - t0) * 1000:.0f}", flush=True)
        print("::endgroup::", flush=True)


def verify_trace_library(trace_lib):
    binary = trace_lib.read_bytes()
    if b"ZAN_TEST_ACTION_TRACE_FILE" not in binary:
        raise RuntimeError("Expected action-trace instrumentation in --trace-ui library")
    if sys.platform == "darwin" and trace_lib.name == mac_candidate.REMOTE:
        gpu = trace_lib.with_name(mac_candidate.GPU)
        if not gpu.is_file() or b"ZAN_TEST_ACTION_TRACE_FILE" in gpu.read_bytes():
            raise RuntimeError("Expected uninstrumented GPU library beside --trace-ui library")
    if sys.platform == "win32" and trace_lib.name == win_candidate.REMOTE:
        gpu = trace_lib.with_name(win_candidate.GPU)
        if not gpu.is_file() or b"ZAN_TEST_ACTION_TRACE_FILE" in gpu.read_bytes():
            raise RuntimeError("Expected uninstrumented GPU library beside --trace-ui library")


CI_FULL_PHASES = ("profiles", "sidebar", "layout", "trace")
CI_PHASE_GROUPS = {
    "all": CI_FULL_PHASES,
    "profiles-trace": ("profiles", "trace"),
    "sidebar-layout": ("sidebar", "layout"),
}


def run_ci_suites(browser, override, trace_lib=None, *, tier="full", phase_group="all"):
    if tier not in ("smoke", "full"):
        raise RuntimeError(f"Unsupported CI tier: {tier!r}")
    if phase_group not in CI_PHASE_GROUPS:
        raise RuntimeError(f"Unsupported CI phase group: {phase_group!r}")
    if tier != "full" and phase_group != "all":
        raise RuntimeError(f"--ci-group {phase_group!r} requires --tier full")
    selected = CI_PHASE_GROUPS[phase_group]
    if "trace" in selected and phase_group != "all" and trace_lib is None:
        raise RuntimeError(f"--ci-group {phase_group!r} requires --trace-ui")
    if "trace" not in selected and trace_lib is not None:
        raise RuntimeError(f"--ci-group {phase_group!r} does not accept --trace-ui")
    t_total = time.monotonic()
    failures = []
    phases = []
    executed_cases = []
    global _EXECUTED_CASES
    prev_cases = _EXECUTED_CASES
    _EXECUTED_CASES = executed_cases

    def run_phase(label, fn):
        phases.append(label)
        try:
            run_ci_phase(label, fn)
        except Exception as exc:
            traceback.print_exc()
            print(f"::error::[phase={label}] {exc}", flush=True)
            failures.append((label, exc))

    try:
        if tier == "smoke":
            run_phase(
                "Run profiles",
                lambda: check_profiles(browser, override, include_multiselect=False, include_e2e=True, smoke=True),
            )
        else:
            if "profiles" in selected:
                run_phase(
                    "Run profiles",
                    lambda: check_profiles(browser, override, include_multiselect=True, include_e2e=True),
                )
            if "sidebar" in selected:
                run_phase("Run sidebar", lambda: check_sidebar_actions(browser, override))
            if "layout" in selected:
                run_phase("Run layout", lambda: layout_cases(browser, override))
        if "trace" in selected and trace_lib is not None:
            try:
                t_swap = time.monotonic()
                trace_override = (win_candidate.swap_libraries(browser, trace_lib) if sys.platform == "win32"
                                  else mac_candidate.swap_libraries(browser, trace_lib))
                print(f"[timing] swap_trace_ui ms={(time.monotonic() - t_swap) * 1000:.0f}", flush=True)
            except Exception as exc:
                traceback.print_exc()
                print(f"::error::[phase=Run trace] {exc}", flush=True)
                failures.append(("Run trace", exc))
            else:
                TRACE.configure(True)
                try:
                    run_phase("Run trace", lambda: check_profiles(browser, trace_override))
                finally:
                    TRACE.configure(False)
    finally:
        _EXECUTED_CASES = prev_cases
        tag = f"[tier={tier}]" if phase_group == "all" else f"[tier={tier} group={phase_group}]"
        print(
            f"{tag} phases={','.join(phases)} executed_cases={len(executed_cases)} "
            f"cases={','.join(executed_cases)}",
            flush=True,
        )
        print(f"[timing] suites_total ms={(time.monotonic() - t_total) * 1000:.0f}", flush=True)
    if failures:
        summary = "; ".join(f"{label}: {exc}" for label, exc in failures)
        raise RuntimeError(f"CI suites failed ({len(failures)} phase(s)): {summary}")
    if not executed_cases:
        raise RuntimeError(f"CI tier={tier} group={phase_group} executed 0 cases (phases={phases!r})")


_WIN_REMOTE_DLLS = ("zan_remote.dll", "zan_invar_gpu.dll")


def expected_win_remote_host(mode="default", host_default_remote=True, *, local_lib_override=False):
    _ = mode
    return bool(host_default_remote and not local_lib_override)


def require_win_default_remote_host(manifest, exe, mode="default"):
    """Windows hosts must advertise default remote GPU UI support (ADR-017)."""
    _ = mode
    if not win_candidate.host_defaults_remote(exe):
        version = json.loads(Path(manifest).read_text(encoding="utf-8"))["engineVersion"]
        raise RuntimeError(
            f"Manifest {version} expects Windows remote host, but {exe} lacks "
            f"{win_candidate.WIN_REMOTE_DEFAULT_MARKER.decode('ascii')}"
        )


def verify_win_remote_dlls(exe):
    missing = [name for name in _WIN_REMOTE_DLLS if not exe.with_name(name).is_file()]
    if missing:
        raise RuntimeError(
            f"Missing required Windows remote GPU UI DLL(s) beside {exe}: {', '.join(missing)}"
        )
    digests = {name: hashlib.sha256(exe.with_name(name).read_bytes()).hexdigest() for name in _WIN_REMOTE_DLLS}
    print("Windows Remote GPU DLLs", " ".join(f"{name}={digests[name]}" for name in _WIN_REMOTE_DLLS), flush=True)
    return digests


def meets_min_engine_version(version: str, min_version: tuple[int, ...] = (0, 4, 5)) -> bool:
    if version.startswith("dev-"):
        return True
    return tuple(map(int, version.split("-")[0].split("."))) >= min_version


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=not TRACE.enabled)
    parser.add_argument("--suite", choices=("profiles", "sidebar", "layout", "ci", "extended_smoke", "atc"),
                        help="Run a single suite (or ci for all CI suites on one staged browser).")
    parser.add_argument("--tier", choices=("smoke", "full"), default="full",
                        help="CI suite tier (smoke or full; only valid with --suite ci).")
    parser.add_argument("--ci-group", choices=tuple(CI_PHASE_GROUPS), default="all",
                        help="Full-tier CI phase subset (all, profiles-trace, or sidebar-layout; only valid with --suite ci --tier full).")
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--ui", type=Path)
    parser.add_argument("--trace-ui", type=Path,
                        help="Action-trace UI library for the final phase of --suite ci.")
    parser.add_argument("--manifest", type=Path, default=Path("engine-manifest.json"))
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text())
    version = manifest["engineVersion"]
    if not meets_min_engine_version(version):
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
    trace_lib = args.trace_ui.resolve(strict=True) if args.trace_ui else None
    if args.suite == "ci":
        if TRACE.enabled or not lib:
            raise RuntimeError("--suite ci requires --ui without ZAN_REQUIRE_ACTION_TRACE")
        if args.ci_group != "all" and args.tier != "full":
            raise RuntimeError(f"--ci-group {args.ci_group!r} requires --tier full")
        if args.ci_group == "profiles-trace" and trace_lib is None:
            raise RuntimeError("--ci-group profiles-trace requires --trace-ui")
        if args.ci_group == "sidebar-layout" and trace_lib is not None:
            raise RuntimeError("--ci-group sidebar-layout does not accept --trace-ui")
        if trace_lib is not None:
            verify_trace_library(trace_lib)
    else:
        if trace_lib is not None:
            raise RuntimeError("--trace-ui requires --suite ci")
        if args.tier != "full":
            raise RuntimeError("--tier smoke requires --suite ci")
        if args.ci_group != "all":
            raise RuntimeError("--ci-group requires --suite ci")
    packaged_lib = (mac_candidate.packaged(exe) if sys.platform == "darwin" and not lib
                    else win_candidate.packaged(exe, args.manifest) if sys.platform == "win32" and not lib
                    else None)
    binary = (lib or packaged_lib).read_bytes()
    if (b"ZAN_TEST_ACTION_TRACE_FILE" in binary) != TRACE.enabled or (TRACE.enabled and not lib):
        raise RuntimeError("Expected instrumentation only on the dedicated test library")
    if TRACE.enabled and args.suite != "profiles":
        raise RuntimeError("Action tracing requires explicit --suite profiles")
    print("Real Chromium", manifest["chromiumVersion"], version, exe,
          "UI SHA256", hashlib.sha256(binary).hexdigest(),
          flush=True)
    t_stage = time.monotonic()
    if sys.platform == "win32" and lib is None:
        require_win_default_remote_host(args.manifest, exe)
    candidate_ctx = (
        win_candidate.candidate
        if sys.platform == "win32"
        else mac_candidate.candidate
    )
    with candidate_ctx(exe, lib) as (browser, override):
        print(f"[timing] stage_candidate ms={(time.monotonic() - t_stage) * 1000:.0f}", flush=True)
        if sys.platform == "win32" and expected_win_remote_host(
            "default", win_candidate.host_defaults_remote(browser),
            local_lib_override=override is not None,
        ):
            verify_win_remote_dlls(browser)
        if args.suite == "ci":
            run_ci_suites(browser, override, trace_lib, tier=args.tier, phase_group=args.ci_group)
        elif args.suite == "extended_smoke":
            import extended_smoke
            extended_smoke.run(
                browser,
                override,
                launch,
                until,
                seed_compact_spaces,
            )
            if sys.platform == "win32":
                import win_gpu_fallback_probe
                for fallback_mode in win_gpu_fallback_probe.VALID_MODES:
                    probe_report = win_gpu_fallback_probe.run_probe(
                        browser, mode=fallback_mode, timeout_s=30.0
                    )
                    print(
                        "PASS win_gpu_fallback_probe",
                        json.dumps(
                            {
                                "mode": probe_report.get("mode"),
                                "metrics": probe_report.get("metrics"),
                                "navigation": probe_report.get("navigation"),
                            },
                            ensure_ascii=False,
                        ),
                        flush=True,
                    )
        elif args.suite == "atc":
            import atc_routing
            with search_provider() as (base, _, _):
                atc_routing.run_atc_routing(browser, override, until, base)
            print("PASS atc_routing", flush=True)
            return
        elif args.suite == "layout":
            start = time.monotonic()
            layout_cases(browser, override)
            print(f"Real layout gate passed in {time.monotonic() - start:.1f}s")
            return
        else:
            if args.suite in (None, "profiles"):
                check_profiles(browser, override)
            if args.suite in (None, "sidebar"):
                check_sidebar_actions(browser, override)
    if lib and (output := os.getenv("GITHUB_OUTPUT")):
        with open(output, "a", encoding="utf-8") as stream:
            print(f"engine_exe={exe.as_posix()}", file=stream)


if __name__ == "__main__":
    main()
