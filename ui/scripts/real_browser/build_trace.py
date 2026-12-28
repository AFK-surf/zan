"""Build a separate test UI library and verify the runtime tree on this platform."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

_REAL_BROWSER_DIR = str(Path(__file__).resolve().parent)
if _REAL_BROWSER_DIR not in sys.path:
    sys.path.insert(0, _REAL_BROWSER_DIR)
_SCRIPTS_DIR = str(Path(__file__).resolve().parent.parent)
if _SCRIPTS_DIR not in sys.path:
    sys.path.insert(0, _SCRIPTS_DIR)

import mac_candidate
import win_candidate
from runtime_inventory import TABLE, check_tree, table
from win_subprocess import run_capture


def inject_trace_cc_flag(manifest_text: str) -> str:
    """Inject `-DZAN_TEST_ACTION_TRACE` into `[link]`'s `cc_flags` without touching `[link.windows]`."""
    lines = manifest_text.splitlines(keepends=True)
    in_link = False
    matches: list[int] = []
    for idx, line in enumerate(lines):
        stripped = line.strip()
        if stripped.startswith("[") and stripped.endswith("]"):
            in_link = stripped == "[link]"
            continue
        if in_link and not stripped.startswith("#"):
            count = line.count("cc_flags = [")
            if count:
                matches.extend([idx] * count)
    if len(matches) != 1:
        raise ValueError("Expected one [link] native compiler flags list")
    target_idx = matches[0]
    lines[target_idx] = lines[target_idx].replace(
        "cc_flags = [", 'cc_flags = ["-DZAN_TEST_ACTION_TRACE", ', 1
    )
    return "".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inventory", type=Path, help="inventory written by the full zan_shell test run")
    args = parser.parse_args(argv)
    root = Path.cwd()
    package = root / "ui/packages/zan_shell"
    pion = os.environ["PIONC"]
    # `{ std = true }` dependencies resolve in `$PION_SRC/std`: the std/ fetch-deps.sh pins in ui/deps/pion unless set (as
    # verify-native-ui.sh does).
    if not os.environ.get("PION_SRC") and (root / "ui/deps/pion/std/os/pion.toml").is_file():
        os.environ["PION_SRC"] = str(root / "ui/deps/pion")
    reviewed = table(TABLE.read_text(encoding="utf8").splitlines())
    with tempfile.TemporaryDirectory(prefix=".inventory-out-") as inv_dir:
        inv_out = args.inventory
        if inv_out is None:
            inv_out = Path(inv_dir) / "inventory.tsv"
            env = os.environ.copy()
            env["ZAN_RUNTIME_INVENTORY_OUT"] = str(inv_out)
            run = run_capture(
                [pion, "test", str(package), "--filter", "runtime native host entry inventory"],
                env=env,
                prefix="zan_build_trace_",
            )
            if run.returncode:
                sys.exit(run.stdout)
        if not inv_out.is_file():
            raise RuntimeError(f"Expected runtime inventory output file: {inv_out}")
        inv_text = inv_out.read_text(encoding="utf8")
        if not inv_text.strip():
            raise RuntimeError(f"Empty runtime inventory output file: {inv_out}")
        check_tree(inv_text.splitlines(), reviewed)
    # Keep relative manifest dependencies intact. The production package and output
    # library are never edited; only this disposable manifest enables the trace.
    out = root / "ui/out/trace" / (win_candidate.libraries()[0] if os.name == "nt" else mac_candidate.libraries()[0])
    out.parent.mkdir(parents=True, exist_ok=True)
    if out.name == mac_candidate.REMOTE:
        subprocess.run(["bash", "ui/scripts/build-mac-remote.sh", str(out), "--trace"], check=True)
    elif out.name == win_candidate.REMOTE:
        subprocess.run([sys.executable, "-B", "ui/scripts/build-win-remote.py", "--out", str(out), "--trace"], check=True)
    else:
        with tempfile.TemporaryDirectory(prefix=".inventory-", dir=package.parent) as temporary:
            test_package = Path(temporary)
            shutil.copytree(package, test_package, dirs_exist_ok=True)
            manifest = test_package / "pion.toml"
            original = manifest.read_text(encoding="utf8")
            manifest.write_text(inject_trace_cc_flag(original), encoding="utf8")
            subprocess.run([pion, "build", "--no-main", "--emit-cdylib", str(out), str(test_package)], check=True)
    marker = b"ZAN_TEST_ACTION_TRACE_FILE"
    if marker not in out.read_bytes() or marker in (out.parent.parent / out.name).read_bytes():
        raise RuntimeError("Unexpected trace capability in test or production UI library")
    print(f"{len(reviewed)} runtime actions verified; test and production binaries checked")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
