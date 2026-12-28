"""Run independent updater builds and checks after the first locked check warms dependencies.

With --run-parity, command parity starts as soon as the five Pion binaries it runs are
built, overlapping the rest of the queue (mostly `pionc test`) instead of waiting for it.
"""
from concurrent.futures import FIRST_COMPLETED, ThreadPoolExecutor, wait
import os
from pathlib import Path
import subprocess
import sys

PACKAGE = "updater/pion"
# parity_test.py flag -> binary in RUNNER_TEMP.
PARITY_BINARIES = (
    ("--pion-bin", "zan-updater-pion.exe"),
    ("--launcher-bin", "ZanLauncher.exe"),
    ("--launcher-release-bin", "ZanLauncher-release.exe"),
    ("--setup-bin", "zan-setup-pion.exe"),
    ("--machine-setup-bin", "zan-setup-machine.exe"),
)


def run(command, env=None):
    print("+", subprocess.list2cmdline(command), flush=True)
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
    print(f"{subprocess.list2cmdline(command)} exited {result.returncode}", flush=True)
    sys.stdout.buffer.write(result.stdout)
    sys.stdout.buffer.flush()
    result.check_returncode()


def plan(pionc, temp):
    """Returns (builds, others): builds produce PARITY_BINARIES, keyed by output name."""
    builds = {
        "ZanLauncher-release.exe": ["node", "scripts/release/win-pion-build.mjs", "launcher", "1.2.3-rc.1",
                                    str(temp / "ZanLauncher-release.exe")],
    }
    for suffix, name in (("", "zan-updater-pion.exe"), ("/launcher", "ZanLauncher.exe"),
                         ("/setup", "zan-setup-pion.exe"), ("/setup/machine", "zan-setup-machine.exe")):
        builds[name] = [pionc, "build", "--locked", PACKAGE + suffix, "-o", str(temp / name)]
    others = [[pionc, "check", "--locked", "--json", f"{PACKAGE}/{sub}"]
              for sub in ("launcher", "setup", "setup/machine", "updater", "updater_e2e")]
    others.append(["node", "--test", "scripts/release/package-win-sfx.test.mjs"])
    return builds, others


def parity_command(temp, quiet_gate=None):
    args = [arg for flag, name in PARITY_BINARIES for arg in (flag, str(temp / name))]
    if quiet_gate is not None:
        args.extend(["--quiet-gate-file", str(quiet_gate)])
    return [sys.executable, "-X", "utf8", "updater/pion/parity_test.py", *args]


def parity_env():
    # The workflow's MSVC clang stays out of parity's tools, as its former `set "CC="`.
    return {k: v for k, v in os.environ.items() if k.upper() not in ("CC", "CXX")}


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    run_parity_flag = "--run-parity" in argv
    pionc = os.environ["PIONC"]
    temp = Path(os.environ["RUNNER_TEMP"])
    builds, others = plan(pionc, temp)
    # The longest command first, then what parity needs, then the rest.
    commands = [[pionc, "test", "--locked", "--json", PACKAGE], *builds.values(), *others]
    quiet_gate = temp / f"zan-parity-quiet-{os.getpid()}.ready"
    quiet_gate.unlink(missing_ok=True)
    quiet_written = False

    def signal_quiet(state):
        nonlocal quiet_written
        if quiet_written:
            return
        quiet_written = True
        quiet_gate.write_text(f"{state}\n", encoding="utf-8")

    # Each linker has a distinct output. Stop scheduling on failure and drain
    # running commands (parity included) before the runner can pack or clean up the shared CAS.
    try:
        with ThreadPoolExecutor(4) as pool, ThreadPoolExecutor(1) as parity_pool:
            futures = [pool.submit(run, cmd) for cmd in commands]
            pool_futures = set(futures)
            build_futures = futures[1:1 + len(builds)]
            pending, succeeded = set(futures), set()
            parity = None
            try:
                while pending:
                    done, pending = wait(pending, return_when=FIRST_COMPLETED)
                    for future in done:
                        future.result()
                        succeeded.add(future)
                    if run_parity_flag and parity is None and succeeded.issuperset(build_futures):
                        parity = parity_pool.submit(run, parity_command(temp, quiet_gate), parity_env())
                        pending.add(parity)
                    if pending.isdisjoint(pool_futures):
                        signal_quiet("ready")
            except BaseException:
                for future in futures:
                    future.cancel()
                # Release parity's quiet gate immediately so draining it never blocks on a failed/cancelled pool.
                signal_quiet("abort")
                raise
    finally:
        quiet_gate.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
