"""Run independent updater builds and checks after the first locked check warms dependencies."""
from concurrent.futures import ThreadPoolExecutor, as_completed
import os
from pathlib import Path
import subprocess
import sys


def run(command):
    print("+", subprocess.list2cmdline(command), flush=True)
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(f"{subprocess.list2cmdline(command)} exited {result.returncode}", flush=True)
    sys.stdout.buffer.write(result.stdout)
    sys.stdout.buffer.flush()
    result.check_returncode()


def main():
    pionc = os.environ["PIONC"]
    temp = Path(os.environ["RUNNER_TEMP"])
    package = "updater/pion"
    commands = [
        [pionc, "test", "--locked", "--json", package],
        ["node", "--test", "scripts/release/package-win-sfx.test.mjs"],
        ["node", "scripts/release/win-pion-build.mjs", "launcher", "1.2.3-rc.1",
         str(temp / "ZanLauncher-release.exe")],
    ]
    commands.extend([pionc, "check", "--locked", "--json", f"{package}/{sub}"]
                    for sub in ("launcher", "setup", "setup/machine", "updater", "updater_e2e"))
    commands.extend([pionc, "build", "--locked", package + suffix, "-o", str(temp / name)]
                    for suffix, name in (("", "zan-updater-pion.exe"), ("/launcher", "ZanLauncher.exe"),
                                         ("/setup", "zan-setup-pion.exe"), ("/setup/machine", "zan-setup-machine.exe")))
    # Each linker has a distinct output. Stop scheduling on failure and drain
    # running commands before the runner can pack or clean up the shared CAS.
    with ThreadPoolExecutor(4) as pool:
        futures = [pool.submit(run, cmd) for cmd in commands]
        try:
            for future in as_completed(futures):
                future.result()
        except Exception:
            for future in futures:
                future.cancel()
            raise


if __name__ == "__main__":
    main()
