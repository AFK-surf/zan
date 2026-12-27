"""Match fresh native trees and actual browser input receipts to reviewed actions."""
import argparse
from collections import Counter
from contextlib import contextmanager
import os
from pathlib import Path
import subprocess
import sys

TABLE = Path(__file__).with_name("runtime.tsv")
PREFIX = "ZAN_ENTRY\t"


# Concrete attach kinds from resolve_surface_builder. A new fixture must
# declare its own surface. A page menu is separate from the sidebar's menus.
SURFACES = {
    "sidebar": "sidebar",
    "app-menu": "sidebar",
    "tab-menu": "sidebar",
    "site-controls": "sidebar",
    "virtual-top": "sidebar",
    "virtual-bottom": "sidebar",
    "settings-chromium": "overlay",
    "settings-create": "overlay",
    "settings-profiles": "overlay",
    "settings-rename-secondary": "overlay",
    "settings-delete": "overlay",
    "page-menu": "context_menu",
    "toast": "toast",
    "new-tab-page": "ntp",
}


# Fixture states a platform's real browser does not show, and so never observes: the Zan Menu is the sidebar's on
# Windows alone (macOS keeps its menu bar, view.pion's top_leading_slot), and only Windows and macOS run the trace.
STATE_PLATFORMS = {"app-menu": ("win32",)}


def table(lines):
    result, cases = {}, set()
    for line in lines:
        status, state, control, ordinal, action, methods = line.rstrip("\r\n").split("\t")
        key = state, control, ordinal, action
        if state not in SURFACES:
            raise ValueError(f"Unknown fixture surface: {state}")
        if status.startswith("case_"):
            if status in cases or status == "case_":
                raise ValueError(f"Invalid or reused native case: {status}")
            cases.add(status)
        if key in result or not (status == "local" or status.startswith(("case_", "gap:", "exempt:"))):
            raise ValueError(f"Invalid runtime row: {line}")
        if ((status == "local") != (methods == "-")
                or status in ("gap:", "exempt:") or not control or not methods):
            raise ValueError(f"Invalid status or missing method: {line}")
        result[key] = status, methods
    return result


def check_tree(lines, reviewed):
    actual = Counter(line[len(PREFIX):].rstrip("\r\n") for line in lines if line.startswith(PREFIX))
    expected = Counter("\t".join((*key, methods)) for key, (_, methods) in reviewed.items())
    if not actual or actual != expected:
        raise ValueError(f"Missing runtime actions: {list((expected-actual).elements())}\n"
                         f"New runtime actions: {list((actual-expected).elements())}")


def check_debt(current, previous):
    for key, (status, methods) in current.items():
        if status.startswith(("gap:", "exempt:")) and previous.get(key) != (status, methods):
            state, control, ordinal, action = key
            migrated = (state, "Button/" + control[4:], ordinal, action) if control.startswith("Tab/") else None
            if (status == "gap:historical" and migrated is not None and migrated not in current
                    and previous.get(migrated) == (status, methods)):
                continue
            raise ValueError(f"New or changed runtime debt: {key} [{methods}]")


def check_receipts(reviewed, observed, platform=None):
    """Every reviewed case observed, or with `platform` every case of a state that platform shows."""
    def shown(state):
        return platform is None or platform in STATE_PLATFORMS.get(state, (platform,))
    expected = {(case, *key, methods) for key, (case, methods) in reviewed.items()
                if case.startswith("case_") and shown(key[0])}
    if expected != observed:
        raise ValueError(f"Missing browser observations: {expected-observed}; unexpected: {observed-expected}")


# Plumbing a surface sends on its own, not an action of the input:
# - `setSidebarTransientOpen`: as a sidebar menu opens or closes, the sidebar tells a host that keeps one
#   (`sidebarTransientDismissV1`) whether a transient popup is out (view.pion), so a press that closes the menu is
#   followed by `setSidebarTransientOpen`.
# - `overlayGlassRegion`: on macOS hosts with `overlayGlassV1`, opening/closing an overlay (Settings or MRU Switcher)
#   updates or releases its behind-window glass region (mru_switcher_surface.pion); Windows and static fixtures do not
#   send it.
# - `popupGeometry`: opening a sidebar menu/popover asks the host for native popup geometry before `popupOpen`
#   (popup_client.pion); popup sizing plumbing, not a user action.
TRANSIENT_PLUMBING = {"setSidebarTransientOpen", "overlayGlassRegion", "popupGeometry"}


def direct_methods(rows, surface):
    methods = []
    for row in rows:
        origin, phase, method = row.split("\t")
        if phase not in ("direct", "reply"):
            raise ValueError(f"Unknown bridge phase: {phase}")
        if method in TRANSIENT_PLUMBING:
            continue
        if origin == surface and phase == "direct":
            methods.append(method)
    return methods


class ActionTrace:
    def __init__(self):
        self.configure(os.environ.get("ZAN_REQUIRE_ACTION_TRACE") == "1")

    def configure(self, enabled):
        self.enabled = bool(enabled)
        self.reviewed = table(TABLE.read_text(encoding="utf8").splitlines()) if self.enabled else {}
        self.observed = set()
        self.pending = None

    def finish(self):
        # The first matching prefix may still be followed by another write.
        # Re-read from the original offset after the UI result and before input.
        if self.pending is not None:
            receipt, delivered = self.pending
            if not delivered():
                raise AssertionError(f"Incomplete native request sequence: {receipt}")
            self.observed.add(receipt)
            self.pending = None
            print("Native action receipt", *receipt, flush=True)

    def check_complete(self):
        self.finish()
        check_receipts(self.reviewed, self.observed, platform=sys.platform)

    def role(self, case, state, label, action="activate"):
        # A name field is given up by Enter ("enter"); a button or menu item is pressed ("activate").
        roles = ("TextField",) if action == "enter" else ("Button", "MenuItem")
        role, = [role for role in roles
                 if self.reviewed.get((state, role + "/" + label, "0", action), (None,))[0] == case]
        return role

    @contextmanager
    def input(self, browser, case, state, role, label, until, action="activate"):
        key = state, role + "/" + label, "0", action
        declared, methods = self.reviewed[key]
        if case != declared:
            raise AssertionError(f"{key} belongs to {declared}, was exercised by {case}")
        self.finish()
        receipt = (case, *key, methods)
        if receipt in self.observed:
            raise AssertionError(f"Repeated input: {case}")
        path = browser.profile / "native-actions.tsv"
        size = path.stat().st_size if path.exists() else 0
        yield
        surface = SURFACES[state]
        expected = methods.split(",")

        def delivered():
            if not path.exists():
                return False
            with path.open("rb") as stream:
                stream.seek(size)
                rows = stream.read().decode("utf8").splitlines()
            seen = direct_methods(rows, surface)
            if seen != expected[:len(seen)]:
                raise AssertionError(f"{state}/{label}: expected {expected}, actual methods {seen}")
            return seen == expected

        until(f"{surface} emitted {methods} after {label}", delivered, browser.proc)
        self.pending = receipt, delivered


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", type=Path)
    parser.add_argument("--base")
    args = parser.parse_args()
    reviewed = table(TABLE.read_text(encoding="utf8").splitlines())
    if args.log:
        with args.log.open(encoding="utf8") as log:
            check_tree(log, reviewed)
    if args.base:
        relative = "ui/scripts/real_browser/runtime.tsv"
        if subprocess.check_output(["git", "ls-tree", args.base, "--", relative]):
            prior = subprocess.check_output(["git", "show", f"{args.base}:{relative}"], text=True)
            check_debt(reviewed, table(prior.splitlines()))
    print(f"Checked {len(reviewed)} reviewed native actions")
