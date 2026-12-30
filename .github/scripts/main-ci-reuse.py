"""List classifier outputs covered by successful ci.yml runs, or 'run' without proof."""
import argparse
import http.client
import json
import os
import re
import subprocess
import sys
import time
from datetime import datetime, timedelta, timezone
from urllib.parse import urlsplit

WORKFLOW = "CI (Native UI & Updater)"
GROUP_WRITERS = {
    "updater": {"Pion Updater Tests"},
    "updater_win": {"Pion Updater Tests (Windows)"},
    "installer": {"Windows Single-File Pion+Invar SFX E2E Smoke"},
    "ui_mac": {"Native GPU UI (Pion+Invar macOS Tests & AppKit Smoke)"},
    "ui_offline": {"Native UI Offline Tests (C++20 Sanitizers & Python)"},
    "ui_win": {"Native GPU UI (Pion+Invar Windows DLL & Win32 Embed Smoke)"},
    "patch_cold": {"Patch Manifest Cold Check"},
    "mobile": {"Mobile Workspace (Pion+Invar Fast Check)"},
}
INPUTS = ("ui/deps.env", "updater/pion/pion.toml", "updater/pion/pion.lock")
REACH_INPUTS = ("ui/packages/shell_ui/pion.lock", "ui/packages/zan_shell/pion.lock")
PATCH_COLD_INPUTS = (
    "engine/VERSION",
    "engine-manifest.json",
    "engine/patches/manifest.json",
    "engine/scripts/verify-m159-headers.mjs",
    "engine/overlay/",
    "engine/patches/",
)
ICON_PACK_PATHS = ("ui/scripts/deps-icons.sh", "ui/scripts/gen_icon_pack.py", "ui/scripts/icon_map.txt",
                   "ui/scripts/icon_pack_empty/", "ui/scripts/icon_pack_invar_icons/")
GROUP_PUSH_INPUTS = {
    "ui_offline": ICON_PACK_PATHS,
    "ui_mac": (*REACH_INPUTS, *ICON_PACK_PATHS, "installer/ui/"),
    "ui_win": (*REACH_INPUTS, *ICON_PACK_PATHS),
    "patch_cold": PATCH_COLD_INPUTS,
    "mobile": ("mobile/deps.env", "mobile/pion.toml", "mobile/pion.lock",
               "mobile/packaging/host_entry/pion.toml", "mobile/packaging/host_entry/pion.lock"),
}
# Active main pushes refresh drifted UI caches on a per-OS cooldown (idle periods cost 0).
# Pin changes in INPUTS and GROUP_PUSH_INPUTS always bypass cooldowns and refresh immediately.
GROUP_COOLDOWNS = {
    "ui_offline": timedelta(minutes=60),
    "ui_win": timedelta(minutes=30),
    "ui_mac": timedelta(minutes=120),
}

# Push reuse checks shared pins and per-OS path drift + cooldowns. Scheduled refreshes compare
# each group's own inputs, so unrelated or other-OS commits do not invalidate every cache on main.
UPDATER_PATHS = ("updater/",)
UI_BASE_PATHS = ("ui/deps.env", "ui/packages/", "ui/native/", "ui/scripts/", "engine/overlay/",
                 "updater/pion/pion.toml", "updater/pion/pion.lock")
WIN_ONLY_EXCLUDES = (
    ":(exclude,glob)ui/native/*_win.*",
    ":(exclude,glob)ui/native/*_win_*",
    ":(exclude,glob)ui/native/win_*",
    ":(exclude,glob)ui/scripts/run_win_*",
    ":(exclude,glob)ui/scripts/build-win-*",
    ":(exclude,glob)ui/scripts/win_*",
    ":(exclude,glob)ui/scripts/*_win_*",
    ":(exclude,glob)ui/scripts/*_win.*",
    ":(exclude,glob)ui/scripts/compact_header_policy_test.*",
    ":(exclude,glob)ui/scripts/real_browser/windows.py",
    ":(exclude,glob)ui/packages/frame_log/desktop_win.cpp",
    ":(exclude,glob)engine/overlay/**/*_win.*",
    ":(exclude,glob)engine/overlay/**/*_win_*",
    ":(exclude,glob)engine/overlay/**/win_*",
    ":(exclude,glob)engine/overlay/**/*_d3d11.*",
)
MAC_ONLY_EXCLUDES = (
    ":(exclude,glob)ui/native/zan_gpu.c",
    ":(exclude,glob)ui/native/zan_remote.m",
    ":(exclude,glob)ui/native/*_mac.*",
    ":(exclude,glob)ui/native/*_mac_*",
    ":(exclude,glob)ui/native/mac_*",
    ":(exclude,glob)ui/scripts/build-mac-*",
    ":(exclude,glob)ui/scripts/mac_*",
    ":(exclude,glob)ui/scripts/*_mac_*",
    ":(exclude,glob)ui/scripts/*_mac.*",
    ":(exclude,glob)ui/scripts/appkit_*",
    ":(exclude,glob)ui/scripts/remote_*.m",
    ":(exclude,glob)ui/scripts/remote_test.sh",
    ":(exclude,glob)ui/scripts/little_zan_present_test.mm",
    ":(exclude,glob)ui/scripts/check_macos_platform*",
    ":(exclude,glob)ui/scripts/real_browser/mac*.py",
    ":(exclude,glob)ui/packages/frame_log/desktop_mac.mm",
    ":(exclude,glob)engine/overlay/**/*.mm",
    ":(exclude,glob)engine/overlay/**/*_mac.*",
    ":(exclude,glob)engine/overlay/**/*_mac_*",
    ":(exclude,glob)engine/overlay/**/mac_*",
    ":(exclude,glob)engine/overlay/**/*_metal.*",
)
LINUX_ONLY_EXCLUDES = (
    ":(exclude,glob)ui/packages/frame_log/desktop_linux.cpp",
)
GROUP_PATHS = {
    "updater": UPDATER_PATHS,
    "updater_win": (*UPDATER_PATHS, "ui/deps.env"),
    # The installer builds the launcher from updater/ and the installer UI from
    # installer/ui with the Invar revision in ui/deps.env and the icon pack deps-icons.sh
    # writes, independently of ui/packages.
    "installer": (*UPDATER_PATHS, "ui/deps.env", "installer/", "scripts/release/", *ICON_PACK_PATHS),
    "ui_offline": UI_BASE_PATHS,
    "ui_win": (*UI_BASE_PATHS, *MAC_ONLY_EXCLUDES, *LINUX_ONLY_EXCLUDES),
    "ui_mac": (*UI_BASE_PATHS, *WIN_ONLY_EXCLUDES, *LINUX_ONLY_EXCLUDES),
    "patch_cold": PATCH_COLD_INPUTS,
    "mobile": ("mobile/",),
}
MAX_RUNS = 30


def unchanged(base, head, paths):
    return subprocess.run(["git", "diff", "--quiet", base, head, "--", *paths]).returncode == 0


def reuse(head, schedule, groups, api, now):
    def runs(query):
        rows = api("workflows/ci.yml/runs?status=success&per_page=100&" + query)["workflow_runs"]
        return [r for r in rows if r["name"] == WORKFLOW and r["status"] == "completed"
                and r["conclusion"] == "success"]

    skip = set()
    try:
        if not schedule:
            if not any(r["event"] == "merge_group" and r["head_sha"] == head
                       and (r.get("head_branch") or "").startswith("gh-readonly-queue/main/")
                       for r in runs(f"event=merge_group&head_sha={head}")):
                return skip
            skip.update(("browser", "browser_full", "run_extended_smoke", "leak_long", "updater_win_sfx", "updater_win_sfx_pr", "updater_mac", "ui_mac_pr", "ui_win_pr"))

        # Walk newest first. Each job list answers all outstanding groups independently,
        # and no-op runs never extend a group's window.
        def group_window(g):
            return timedelta(hours=24 if schedule or g in GROUP_COOLDOWNS else 4)

        pending = set(groups) & GROUP_WRITERS.keys()
        fetch_window = max((group_window(g) for g in pending), default=timedelta(hours=4))
        since = (now - fetch_window).strftime("%Y-%m-%dT%H:%M:%SZ")
        recent = runs(f"branch=main&created=%3E{since}")
        for run in sorted(recent, key=lambda r: r["created_at"], reverse=True)[:MAX_RUNS]:
            if not pending:
                break
            if run["head_branch"] != "main" or run["event"] not in ("push", "schedule", "workflow_dispatch"):
                continue
            created = datetime.strptime(run["created_at"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)
            age = now - created
            if not timedelta() <= age < fetch_window:
                continue
            pending = {g for g in pending if age < group_window(g)}
            if not pending:
                break
            jobs = api(f"runs/{run['id']}/jobs?per_page=100")["jobs"]
            succeeded = {j["name"] for j in jobs if j["conclusion"] == "success"}
            covered = {group for group in pending if GROUP_WRITERS[group] <= succeeded}
            # workflow_dispatch (e.g. only_job=sync-five-scopes-mac) can run native-ui in build-only
            # mode without full tests or macOS cache saves; never credit it as a ui_mac cache writer.
            if run["event"] == "workflow_dispatch":
                covered.discard("ui_mac")
            if not covered:
                continue
            # A newer writer run with changed inputs rules out an older one for this group.
            pending -= covered
            base = run["head_sha"]
            if not re.fullmatch("[0-9a-f]{40}", base) or subprocess.run(
                    ["git", "merge-base", "--is-ancestor", base, head]).returncode:
                continue
            if schedule:
                covered = {g for g in covered if unchanged(base, head, GROUP_PATHS[g])}
            else:
                if not unchanged(base, head, INPUTS):
                    continue
                covered = {
                    g for g in covered
                    if g not in GROUP_PUSH_INPUTS or unchanged(base, head, GROUP_PUSH_INPUTS[g])
                }
                if not covered:
                    continue
                covered = {
                    g for g in covered
                    if g not in GROUP_COOLDOWNS
                    or unchanged(base, head, GROUP_PATHS[g])
                    or age < GROUP_COOLDOWNS[g]
                }
                if not covered:
                    continue
            print(f"Main cache run {run['id']} at {base} ({created}) covers {sorted(covered)}", file=sys.stderr)
            skip.update(covered)
    except (OSError, http.client.HTTPException, KeyError, TypeError, ValueError) as error:
        # Keep the queue proof and every completed lookup. Unresolved groups still run.
        print(f"Stopping main CI lookup: {error}", file=sys.stderr)
    return skip


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--schedule", action="store_true")
    parser.add_argument("head")
    parser.add_argument("groups", nargs="*")
    args = parser.parse_args()
    endpoint = urlsplit(os.environ.get("GITHUB_API_URL") or "https://api.github.com")
    connection = http.client.HTTPSConnection if endpoint.scheme == "https" else http.client.HTTPConnection
    client = connection(endpoint.hostname, endpoint.port)
    deadline = time.monotonic() + 20

    def api(path):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("Actions lookup deadline exceeded")
        client.timeout = remaining
        if client.sock is not None:
            client.sock.settimeout(remaining)
        url = f"{endpoint.path.rstrip('/')}/repos/{os.environ['GITHUB_REPOSITORY']}/actions/{path}"
        client.request("GET", url, headers={"Authorization": "Bearer " + os.environ["GH_TOKEN"],
                                            "User-Agent": "zan-ci", "Accept": "application/vnd.github+json"})
        response = client.getresponse()
        if response.status != 200:
            raise OSError(f"Actions returned HTTP {response.status}")
        return json.loads(response.read())

    try:
        skipped = reuse(args.head, args.schedule, args.groups or GROUP_WRITERS, api, datetime.now(timezone.utc))
        print(" ".join(sorted(skipped)) or "run")
    finally:
        client.close()


if __name__ == "__main__":
    main()
