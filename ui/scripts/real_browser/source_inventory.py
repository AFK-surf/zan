"""Compare every discovered source site and its possible RPCs with its disposition."""
from io import BytesIO
from pathlib import Path
import re
import subprocess
import tarfile
from tempfile import TemporaryDirectory

from inventory import HERE, inventory

SOURCE = HERE / "source.tsv"
RELATIVE = "ui/scripts/real_browser/source.tsv"
LEGACY = "exempt:pre-existing site without a matching real-browser input"


def rows(lines):
    result = {}
    for row in lines:
        status, key, methods = row.rstrip("\r\n").split("\t")
        if key in result or not methods or not (status.startswith("case_") or
                                                 status.startswith("exempt:") and status[7:].strip()):
            raise ValueError("Invalid source disposition: " + row)
        result[key] = status, methods
    return result


def compare(sites, recorded, prior, runtime):
    expected = {key: methods for key, (_, methods) in sites.items()}
    actual = {key: methods for key, (_, methods) in recorded.items()}
    if expected != actual:
        changed = set(expected.items()) ^ set(actual.items())
        raise ValueError(f"Unreviewed source call sites or method sets: {sorted(changed)}")

    # One native input receipt cannot be spent on a second source location. Its
    # declared control, gesture and method must identify that actual source site.
    bindings = {case: (key, methods) for key, (case, methods) in runtime.items() if case.startswith("case_")}
    if len(bindings) != sum(case.startswith("case_") for case, _ in runtime.values()):
        raise ValueError("Duplicate native case identity")
    used = set()
    for key, (status, methods) in recorded.items():
        if status.startswith("exempt:"):
            if prior.get(key) != (status, methods):
                raise ValueError(f"New or changed exemption: {key} [{methods}]")
            continue
        if status not in bindings or status in used:
            raise ValueError(f"Missing or reused native case for {key}")
        (_, control, ordinal, action), observed = bindings[status]
        # Profile labels have a stable literal prefix and may add the Profile name.
        label = re.search(r'/"([^"\\]+)"', key)
        name = control.partition("/")[2]
        if (observed != methods or f" {action}:" not in key or ordinal != "0" or not label
                or not (name == label[1] or label[1].endswith(" ") and name.startswith(label[1]))):
            raise ValueError(f"{status} cannot bind {control}/{action} to {key} [{methods}]")
        used.add(status)
    if used != set(bindings):
        raise ValueError(f"Native cases missing source sites: {set(bindings)-used}")


def previous(base):
    if subprocess.check_output(["git", "ls-tree", base, "--", RELATIVE]):
        return rows(subprocess.check_output(["git", "show", f"{base}:{RELATIVE}"],
                                             encoding="utf8").splitlines())
    # On the introducing PR bootstrap debt only from source already in its base.
    # Copy regular Pion files only; never extract links or metadata from git.
    archive = subprocess.check_output(["git", "archive", base, "ui/packages"])
    with TemporaryDirectory() as temp, tarfile.open(fileobj=BytesIO(archive)) as tar:
        root = Path(temp)
        for item in tar:
            if item.isfile() and item.name.endswith(".pion"):
                path = root / item.name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(tar.extractfile(item).read())
        return {key: (LEGACY, methods) for key, (_, methods) in inventory(root / "ui/packages").items()}


def check(base, runtime):
    sites = inventory()
    recorded = rows(SOURCE.read_text(encoding="utf8").splitlines())
    compare(sites, recorded, previous(base), runtime)
    print(f"{len(sites)} individual source sites verified")
