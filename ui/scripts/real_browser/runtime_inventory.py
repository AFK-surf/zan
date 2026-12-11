"""Match fresh native trees and actual browser input receipts to reviewed actions."""
import argparse
from collections import Counter
from contextlib import contextmanager
from pathlib import Path

from source_inventory import check as check_source
import os
import subprocess

TABLE = Path(__file__).with_name("runtime.tsv")
PREFIX = "ZAN_ENTRY\t"


def table(lines):
    result = {}
    for line in lines:
        status, state, control, ordinal, action, methods = line.rstrip("\r\n").split("\t")
        key = state, control, ordinal, action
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
    for key, disposition in current.items():
        status, methods = disposition
        if status.startswith(("gap:", "exempt:")) and previous.get(key) != disposition:
            raise ValueError(f"New or changed runtime debt: {key} [{methods}]")


def check_receipts(reviewed, observed):
    expected = {(case, *key, methods) for key, (case, methods) in reviewed.items() if case.startswith("case_")}
    if expected != observed:
        raise ValueError(f"Missing browser observations: {expected-observed}; unexpected: {observed-expected}")


def direct_methods(rows, surface):
    methods = []
    for row in rows:
        origin, phase, method = row.split("\t")
        if phase not in ("direct", "reply"):
            raise ValueError(f"Unknown bridge phase: {phase}")
        if origin == surface and phase == "direct":
            methods.append(method)
    return methods


class ActionTrace:
    def __init__(self):
        self.enabled = os.environ.get("ZAN_REQUIRE_ACTION_TRACE") == "1"
        self.reviewed = table(TABLE.read_text(encoding="utf8").splitlines()) if self.enabled else {}
        self.observed = set()

    @contextmanager
    def input(self, browser, case, state, label, until):
        if not self.enabled:
            yield
            return
        key = state, "Button/" + label, "0", "activate"
        declared, methods = self.reviewed[key]
        if case != declared:
            raise AssertionError(f"{key} belongs to {declared}, was exercised by {case}")
        path = browser.profile / "native-actions.tsv"
        size = path.stat().st_size if path.exists() else 0
        yield
        surface = "overlay" if state.startswith("settings-") else "sidebar"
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
            if seen == expected:
                print("Bridge input receipts:", rows, flush=True)
                return True
            return False

        until(f"{surface} emitted {methods} after {label}", delivered, browser.proc)
        self.observed.add((case, *key, methods))
        print("Real native action", case, state, label, surface, methods, flush=True)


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
        check_source(args.base, reviewed)
        relative = "ui/scripts/real_browser/runtime.tsv"
        if subprocess.check_output(["git", "ls-tree", args.base, "--", relative]):
            prior = subprocess.check_output(["git", "show", f"{args.base}:{relative}"], text=True)
            check_debt(reviewed, table(prior.splitlines()))
    print(f"Checked {len(reviewed)} reviewed native actions")
