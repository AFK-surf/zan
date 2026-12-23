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
    "ui": {"Native GPU UI (Pion+Invar macOS Tests & AppKit Smoke)",
           "Native UI Offline Tests (C++20 Sanitizers & Python)",
           "Native GPU UI (Pion+Invar Windows DLL & Win32 Embed Smoke)"},
    "patch_cold": {"Patch Manifest Cold Check"},
}
INPUTS = ("ui/deps.env", "installer/deps.env", "updater/pion/pion.toml", "updater/pion/pion.lock")
GROUP_PUSH_INPUTS = {
    "ui": ("ui/packages/shell_ui/pion.lock", "ui/packages/zan_shell/pion.lock"),
    "patch_cold": ("engine/VERSION", "engine-manifest.json", "engine/patches/manifest.json"),
}

# Push reuse checks shared pins. Scheduled refreshes also compare each group's own
# inputs, so unrelated commits do not invalidate every cache on main.
UPDATER_PATHS = ("updater/",)
ICON_PACK_PATHS = ("ui/scripts/deps-icons.sh", "ui/scripts/gen_icon_pack.py", "ui/scripts/icon_map.txt",
                   "ui/scripts/icon_pack_empty/")
GROUP_PATHS = {
    "updater": UPDATER_PATHS,
    "updater_win": (*UPDATER_PATHS, "ui/deps.env"),
    # The installer builds the launcher from updater/ and the installer UI from
    # installer/ui with the Invar revision in ui/deps.env and the icon pack deps-icons.sh
    # writes, independently of ui/packages.
    "installer": (*UPDATER_PATHS, "ui/deps.env", "installer/", "scripts/release/", *ICON_PACK_PATHS),
    "ui": ("ui/deps.env", "ui/packages/", "ui/native/", "ui/scripts/", "engine/overlay/",
           "installer/deps.env", "updater/pion/pion.toml", "updater/pion/pion.lock"),
    "patch_cold": ("engine/VERSION", "engine-manifest.json", "engine/patches/manifest.json"),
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
            skip.update(("browser", "leak_long", "updater_win_sfx", "ui_win_pr"))

        # Walk newest first. Each job list answers all outstanding groups. Both UI
        # writers must have succeeded together, and no-op runs never extend a group's window.
        pending = set(groups) & GROUP_WRITERS.keys()
        window = timedelta(hours=24 if schedule else 4)
        since = (now - window).strftime("%Y-%m-%dT%H:%M:%SZ")
        recent = runs(f"branch=main&created=%3E{since}")
        for run in sorted(recent, key=lambda r: r["created_at"], reverse=True)[:MAX_RUNS]:
            if not pending:
                break
            if run["head_branch"] != "main" or run["event"] not in ("push", "schedule", "workflow_dispatch"):
                continue
            created = datetime.strptime(run["created_at"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)
            if not timedelta() <= now - created < window:
                continue
            jobs = api(f"runs/{run['id']}/jobs?per_page=100")["jobs"]
            succeeded = {j["name"] for j in jobs if j["conclusion"] == "success"}
            covered = {group for group in pending if GROUP_WRITERS[group] <= succeeded}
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
