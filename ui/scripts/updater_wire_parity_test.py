#!/usr/bin/env python3
from __future__ import annotations
"""Cross-language Pion zan-updater <-> C++ zan_updater_policy wire parity test.

Validates:
1. The Pion updater's status vocabulary (`UpdateState::wire_name` in
   `updater/pion/src/state.pion`) matches C++ `zan::NormalizeUpdateState` + `ReconcileUpdateStatus`.
2. Packaged native GPU builds keep `bundle_version` authoritative (ignoring
   retired WebUI Layer A `staged_shell` / stale shell `currentVersion`), while
   preserving verified Layer B `pending.json` / Windows `current.json` even when
   a subsequent check fails with `manifest_expired`.
3. Windows installed mode (delta & full `staged_app`, no `pending.json`),
   macOS staged mode (`pending.json` present vs cleared), long numeric SemVer
   prereleases (`99999999999999` -> `100000000000000`), and non-blocking
   `restartToUpdate` ThreadPool dispatch all hold.
"""

import concurrent.futures
import json
import os
import re
import subprocess
import tempfile
from pathlib import Path

from cpp_host_harness import cxx_command

ROOT = Path(__file__).resolve().parents[2]
CXX = os.environ.get("CXX", "clang++")
EXE_EXT = ".exe" if os.name == "nt" else ""


CPP_HARNESS = r"""
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "chrome/browser/ui/zan/zan_updater_policy.h"

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--check-markers") {
    assert(zan::HasMachineLayoutMarker("zan=0.4.7\r\nlayout=machine-application-v1\r\n"));
    assert(zan::HasMachineLayoutMarker("\xef\xbb\xbfzan=0.4.8\r\nlayout=machine-application-v1\r\nsha256=aaaa\r\n"));
    assert(!zan::HasMachineLayoutMarker("zan=0.4.7\r\n"));
    assert(!zan::HasMachineLayoutMarker("layout=machine-application-v1-fake\r\n"));
    auto m = zan::ResolveUpdaterPaths("C:\\Program Files\\Zan\\Application", false, "C:\\Program Files\\Zan");
    assert(m.is_machine_install);
    assert(m.updater_exe == "C:\\Program Files\\Zan\\zan-updater.exe");
    auto u = zan::ResolveUpdaterPaths("C:\\Program Files\\Zan\\Application", false, "");
    assert(!u.is_machine_install);
    return 0;
  }
  if (argc != 16) {
    std::fprintf(stderr, "usage: harness bundle_ver is_mac state st_cur avail layer dl full msg pend_valid pend_ver pend_method pend_dl pend_full pend_resume\n");
    return 2;
  }
  const std::string bundle_ver = argv[1];
  const bool is_mac = std::string(argv[2]) == "1";
  zan::UpdateStatusInfo info;
  info.state = zan::NormalizeUpdateState(argv[3]);
  const std::string st_cur = argv[4];
  info.current_version = !bundle_ver.empty() ? bundle_ver : st_cur;
  info.available_version = argv[5];
  info.layer = zan::NormalizeUpdateLayer(argv[6]);
  info.downloaded_bytes = std::atoll(argv[7]);
  info.full_archive_bytes = std::atoll(argv[8]);
  info.message = argv[9];

  zan::StagedAppTarget staged;
  staged.valid = std::string(argv[10]) == "1";
  staged.version = argv[11];
  staged.method = argv[12];
  staged.downloaded_bytes = std::atoll(argv[13]);
  staged.full_archive_bytes = std::atoll(argv[14]);
  staged.resume = std::string(argv[15]) == "1";

  const zan::UpdateStatusInfo out = zan::ReconcileUpdateStatus(
      bundle_ver, std::move(info), staged, is_mac);
  const int pct = zan::ComputeUpdateSavingsPercent(out.downloaded_bytes,
                                                   out.full_archive_bytes);
  std::printf("%s|%s|%s|%s|%d|%s\n",
              out.state.c_str(),
              out.current_version.c_str(),
              out.available_version.c_str(),
              out.layer.c_str(),
              pct,
              out.message.c_str());
  return 0;
}
"""


def run_cpp(bin_path: Path, *, bundle_ver: str, is_mac: bool,
            status_obj: dict, staged: dict | None = None) -> tuple[str, str, str, str, int, str]:
    st_t = staged or {}
    args = [
        str(bin_path),
        bundle_ver,
        "1" if is_mac else "0",
        str(status_obj.get("state", "")),
        str(status_obj.get("currentVersion", "")),
        str(status_obj.get("availableVersion", "")),
        str(status_obj.get("layer", "")),
        str(int(status_obj.get("downloadedBytes", 0) or 0)),
        str(int(status_obj.get("fullArchiveBytes", 0) or 0)),
        str(status_obj.get("message", "")),
        "1" if st_t.get("valid") else "0",
        str(st_t.get("version", "")),
        str(st_t.get("method", "")),
        str(int(st_t.get("downloadedBytes", 0) or 0)),
        str(int(st_t.get("fullArchiveBytes", 0) or 0)),
        "1" if st_t.get("resume") else "0",
    ]
    out = subprocess.check_output(args, text=True).rstrip("\n")
    st, cur, avail, layer, pct, msg = out.split("|", 5)
    return st, cur, avail, layer, int(pct), msg


def prebuilt_updater_bin(env: dict[str, str] | None = None) -> Path | None:
    """`ZAN_PREBUILT_UPDATER_BIN` names a zan-updater built before this test (run_win_ci.py builds it once,
    ahead of its lanes, so only one pionc writes PION_CACHE_DIR at a time). Unset or empty: build it here."""
    raw = (os.environ if env is None else env).get("ZAN_PREBUILT_UPDATER_BIN", "")
    if not raw:
        return None
    path = Path(raw)
    if not path.is_file():
        raise FileNotFoundError(f"ZAN_PREBUILT_UPDATER_BIN={raw!r} is not a file")
    return path


def updater_build_command(pionc: str | None, prebuilt: Path | None, updater_bin: Path) -> list[str] | None:
    """The pionc command that builds zan-updater here, or None when it is prebuilt or $PIONC is unset."""
    if not pionc or prebuilt is not None:
        return None
    return [pionc, "build", "--locked", str(ROOT / "updater/pion/updater"), "-o", str(updater_bin)]


def main() -> None:
    state_src = (ROOT / "updater/pion/src/state.pion").read_text(encoding="utf-8")
    wire_names = state_src[state_src.index("pub fn UpdateState::wire_name"):]
    states = set(re.findall(r'=> "([a-z0-9_-]+)"', wire_names[:wire_names.index("\n}\n")]))
    assert "staged_app" in states and "up_to_date" in states, f"Unexpected updater states: {states}"

    # Verify non-blocking ThreadPool relaunch + check.lock probe + pending.json parsing in C++ host.
    sidebar_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc").read_text(encoding="utf-8")
    assert "base::BindOnce(&LaunchUpdaterRelaunch, user_data_dir, exe_dir)" in sidebar_src, (
        "restartToUpdate must run LaunchUpdaterRelaunch on ThreadPool (MayBlock), never on UI thread"
    )
    bridge_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_updater_bridge.cc").read_text(encoding="utf-8")
    assert "IsCheckLockHeld(" in bridge_src, "bridge must probe check.lock contention cleanly"
    assert 'updates_dir.AppendASCII("pending.json")' in bridge_src, "bridge must parse pending.json"
    assert "paths.is_machine_install" in bridge_src and 'staged.method == "installer"' in bridge_src, (
        "bridge must reconcile PF64 pending.json installer targets"
    )
    assert "ConfirmedWindowsMachineRoot()" in bridge_src, (
        "bridge must confirm PF64 machine install root before selecting root zan-updater.exe"
    )
    assert '".zan-installed"' in bridge_src and '".zan-staging"' in bridge_src and "HasMachineLayoutMarker(" in bridge_src, (
        "bridge ConfirmedWindowsMachineRoot must recognize both .zan-installed and .zan-staging markers"
    )
    assert "opts.current_directory = base::FilePath::FromUTF8Unsafe(paths.install_root);" in bridge_src, (
        "bridge must set LaunchOptions.current_directory to install_root in machine mode so helper never locks Application"
    )
    overlay_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_overlay_widget.cc").read_text(encoding="utf-8")
    assert 'scope == "about"' in overlay_src, "ZanOverlayWidget::ShowFromHost must preserve scope=about"

    with tempfile.TemporaryDirectory(prefix="zan_updater_wire_") as td:
        tmp = Path(td)
        cpp_src = tmp / "harness.cc"
        cpp_bin = tmp / f"harness{EXE_EXT}"
        cpp_src.write_text(CPP_HARNESS, encoding="utf-8")
        pionc = os.environ.get("PIONC")
        prebuilt = prebuilt_updater_bin()
        updater_bin = prebuilt or tmp / f"zan-updater{EXE_EXT}"

        # Compile the C++20 harness and (when $PIONC is set and nothing is prebuilt) build zan-updater concurrently.
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            cpp_fut = pool.submit(
                subprocess.check_call,
                [
                    *cxx_command(CXX), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    f"-I{ROOT / 'engine/overlay'}",
                    str(cpp_src), "-o", str(cpp_bin),
                ],
            )
            build_cmd = updater_build_command(pionc, prebuilt, updater_bin)
            pion_fut = pool.submit(subprocess.check_call, build_cmd) if build_cmd else None
            cpp_fut.result()
            if pion_fut is not None:
                pion_fut.result()

        for state in sorted(states):
            st, _, _, _, _, _ = run_cpp(
                cpp_bin, bundle_ver="0.3.0", is_mac=False,
                status_obj={"state": state, "currentVersion": "0.3.0", "availableVersion": "0.3.1", "layer": "delta"},
            )
            if state != "idle":
                assert st != "idle", f"Updater wire state {state!r} collapsed to 'idle'!"

        # 1. Windows installed mode (delta & full): requires verified current.json + app-<ver>/chrome.exe.
        win_delta = {
            "state": "staged_app",
            "currentVersion": "0.3.0",
            "availableVersion": "0.3.1",
            "layer": "delta",
            "downloadedBytes": 12_000_000,
            "fullArchiveBytes": 180_000_000,
        }
        win_staged = {"valid": True, "version": "0.3.1", "method": "", "downloadedBytes": 0, "fullArchiveBytes": 0}
        assert run_cpp(cpp_bin, bundle_ver="0.3.0", is_mac=False, status_obj=win_delta, staged=win_staged)[:5] == (
            "ready", "0.3.0", "0.3.1", "delta", 93
        )
        assert run_cpp(cpp_bin, bundle_ver="0.3.0", is_mac=False, status_obj=win_delta, staged=None)[:5] == (
            "up-to-date", "0.3.0", "", "", 0
        )

        # 1b. Windows PF64 machine install mode: staged Setup pending.json (method="installer") -> ready/full.
        pf64_status = {
            "state": "staged_app",
            "currentVersion": "0.4.6",
            "availableVersion": "0.4.7",
            "layer": "full",
            "downloadedBytes": 95_000_000,
            "fullArchiveBytes": 95_000_000,
        }
        pf64_staged = {
            "valid": True,
            "version": "0.4.7",
            "method": "installer",
            "downloadedBytes": 95_000_000,
            "fullArchiveBytes": 95_000_000,
        }
        assert run_cpp(cpp_bin, bundle_ver="0.4.6", is_mac=False, status_obj=pf64_status, staged=pf64_staged)[:5] == (
            "ready", "0.4.6", "0.4.7", "full", 0
        )
        assert run_cpp(cpp_bin, bundle_ver="0.3.1", is_mac=False, status_obj=win_delta, staged=win_staged)[:5] == (
            "up-to-date", "0.3.1", "", "", 0
        )
        # 1c. A PF64 Setup that swapped in 0.4.7 and stopped: the tree already says 0.4.7, and the
        # updater stages 0.4.7 again with "resume". Only that flag offers the same version.
        pf64_resume_status = dict(pf64_status, currentVersion="0.4.7")
        assert run_cpp(cpp_bin, bundle_ver="0.4.7", is_mac=False, status_obj=pf64_resume_status,
                       staged=dict(pf64_staged, resume=True))[:3] == ("ready", "0.4.7", "0.4.7")
        assert run_cpp(cpp_bin, bundle_ver="v0.4.7", is_mac=False, status_obj=pf64_resume_status,
                       staged=dict(pf64_staged, resume=True))[:3] == ("ready", "v0.4.7", "0.4.7")
        assert run_cpp(cpp_bin, bundle_ver="0.4.7", is_mac=False, status_obj=pf64_resume_status,
                       staged=dict(pf64_staged, version="0.4.6", resume=True))[:3] == ("up-to-date", "0.4.7", "")
        assert run_cpp(cpp_bin, bundle_ver="0.4.7", is_mac=False, status_obj=pf64_resume_status,
                       staged=pf64_staged)[:3] == ("up-to-date", "0.4.7", "")
        assert run_cpp(cpp_bin, bundle_ver="0.4.8", is_mac=False, status_obj=pf64_resume_status,
                       staged=dict(pf64_staged, resume=True))[:3] == ("up-to-date", "0.4.8", "")
        # A "v" on either side is the same version: the resume is still offered, nothing older or newer.
        assert run_cpp(cpp_bin, bundle_ver="v0.4.7", is_mac=False, status_obj=pf64_resume_status,
                       staged=dict(pf64_staged, resume=True))[0] == "ready"
        assert run_cpp(cpp_bin, bundle_ver="v0.4.7", is_mac=False, status_obj=pf64_resume_status,
                       staged=pf64_staged)[0] == "up-to-date"
        # The two states the updater's check writes around a resume (machine_client.pion and its tests):
        # swapped but uncommitted -> staged_app with resume=true -> ready; finished, recorded or not ->
        # status up_to_date with the kept pending's resume cleared -> up-to-date.
        assert run_cpp(cpp_bin, bundle_ver="0.4.7", is_mac=False, status_obj=dict(pf64_resume_status, state="staged_app"),
                       staged=dict(pf64_staged, resume=True))[0] == "ready"
        assert run_cpp(cpp_bin, bundle_ver="0.4.7", is_mac=False,
                       status_obj={"state": "up_to_date", "currentVersion": "0.4.7"},
                       staged=dict(pf64_staged, resume=False))[:3] == ("up-to-date", "0.4.7", "")
        win_full = dict(win_delta, layer="full", downloadedBytes=180_000_000)
        assert run_cpp(cpp_bin, bundle_ver="0.3.0", is_mac=False, status_obj=win_full, staged=win_staged)[:5] == (
            "ready", "0.3.0", "0.3.1", "full", 0
        )
        assert run_cpp(cpp_bin, bundle_ver="0.3.1", is_mac=False, status_obj=win_full, staged=win_staged)[:5] == (
            "up-to-date", "0.3.1", "", "", 0
        )

        # 2. Long numeric SemVer prerelease ordering (matches the updater's int64 without C++ overflow).
        for before, after in [
            ("0.3.4-preview.9", "0.3.4-preview.10"),
            ("0.3.4-preview.99999999999999", "0.3.4-preview.100000000000000"),
        ]:
            pre_st = dict(win_delta, currentVersion=before, availableVersion=after)
            pre_staged = {"valid": True, "version": after, "method": "", "downloadedBytes": 0, "fullArchiveBytes": 0}
            assert run_cpp(cpp_bin, bundle_ver=before, is_mac=False, status_obj=pre_st, staged=pre_staged)[0] == "ready"
            assert run_cpp(cpp_bin, bundle_ver=after, is_mac=False, status_obj=pre_st, staged=pre_staged)[0] == "up-to-date"

        # 1d. Machine layout marker helper and ResolveUpdaterPaths (P1-1b):
        subprocess.check_call([str(cpp_bin), "--check-markers"])

        # 3. macOS Layer B pending.json survives subsequent manifest_expired check error.
        mac_pend = {"valid": True, "version": "0.3.2", "method": "delta", "downloadedBytes": 12_000_000, "fullArchiveBytes": 180_000_000}
        assert run_cpp(cpp_bin, bundle_ver="0.3.0", is_mac=True, status_obj=win_delta, staged=mac_pend)[:5] == (
            "ready", "0.3.0", "0.3.2", "delta", 93
        )
        assert run_cpp(cpp_bin, bundle_ver="0.3.0", is_mac=True, status_obj=win_delta, staged=None)[:5] == (
            "up-to-date", "0.3.0", "", "", 0
        )
        expired_st = {"state": "manifest_expired", "currentVersion": "0.3.0", "message": "manifest expired"}
        assert run_cpp(cpp_bin, bundle_ver="0.3.0", is_mac=True, status_obj=expired_st, staged=mac_pend) == (
            "ready", "0.3.0", "0.3.2", "delta", 93, "manifest expired"
        )

        # 4. Retired WebUI Layer A shell status never promotes unbooted version above bundle_version.
        shell_st = {"state": "up_to_date", "currentVersion": "0.3.3", "layer": "shell"}
        assert run_cpp(cpp_bin, bundle_ver="0.3.2", is_mac=True, status_obj=shell_st)[:5] == (
            "up-to-date", "0.3.2", "", "", 0
        )

        # 5. Real updater CLI check (when $PIONC is set or a prebuilt one is given) confirms the Pion binary runs.
        cli_cases = 0
        if pionc or prebuilt is not None:
            ud = tmp / "ud_verify"
            (ud / "updates").mkdir(parents=True)
            (ud / "shell-updates").mkdir(parents=True)
            (ud / "updates/pending.json").write_text(json.dumps({
                "version": "0.3.2",
                "fromVersion": "0.3.0",
                "method": "delta",
                "downloadedBytes": 12_000_000,
                "fullArchiveBytes": 180_000_000,
            }), encoding="utf-8")
            (ud / "shell-updates/active.json").write_text(json.dumps({
                "version": "0.3.1",
                "engineVersion": "159.0.8154.59",
                "sha256": "abc",
                "pendingVerify": True,
                "bootFailures": 0,
            }), encoding="utf-8")
            subprocess.check_call([
                str(updater_bin), "verify-boot",
                "--user-data-dir", str(ud),
                "--pid", str(os.getpid()),
                "--shell-version", "0.3.1",
                "--hold", "10ms",
            ])
            st = json.loads((ud / "updates/status.json").read_text(encoding="utf-8"))
            # Native GPU build keeps authoritative bundle_version 0.3.0 while preserving staged Layer B 0.3.2:
            assert run_cpp(cpp_bin, bundle_ver="0.3.0", is_mac=True, status_obj=st, staged=mac_pend)[:5] == (
                "ready", "0.3.0", "0.3.2", "delta", 93
            )
            cli_cases += 1

        print(f"UPDATER_WIRE_PARITY_PASS states={len(states)} cli_cases={cli_cases}")


if __name__ == "__main__":
    main()
