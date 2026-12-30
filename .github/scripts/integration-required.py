#!/usr/bin/env python3
"""Judge the Integration Required job of .github/workflows/ci.yml: one stable check for the branch ruleset.

It passes only when `changes` succeeded with a well-formed classification, every job the classification switches on
ended in success, and every other job was skipped as planned. A failure, a cancellation, a job skipped although it
was due, or a job that ran although it was not due (this table out of date with ci.yml) fails it.

Inputs (environment): NEEDS_JSON (`toJSON(needs)`), EVENT_NAME (github.event_name), PR_DRAFT
(github.event.pull_request.draft; empty outside pull requests), SCHEDULE_CRON (github.event.schedule). `--spec`
prints {job: if-expression} so test-classify-ci-changes.sh can hold this table to ci.yml. Standard library only.
"""
import json
import os
import sys

OUTPUTS = ("updater", "updater_win", "updater_win_updater", "updater_win_sync", "updater_win_sfx", "updater_win_sfx_pr", "updater_mac", "installer", "ui_mac", "ui_mac_pr", "ui_offline", "ui_win", "ui_win_pr", "browser", "browser_full", "run_extended_smoke", "leak_long", "patch_cold", "mobile")

# One definition for both --spec and the gate. Ready and draft PRs use the same updater checks.
def job(name, output, *excluded, pr_output=None, only_aliases=()):
    parts = [f"needs.changes.outputs.{output} == 'true'"]
    if pr_output is not None:
        parts.append(f"(github.event_name != 'pull_request' || needs.changes.outputs.{pr_output} == 'true')")
    for event in excluded:
        parts.append(f"github.event_name != '{event}'")
    allowed = (name, *only_aliases)
    only_checks = " || ".join(f"needs.changes.outputs.only_job == '{j}'" for j in allowed)
    parts.append(f"(github.event_name != 'workflow_dispatch' || needs.changes.outputs.only_job == '' || {only_checks})")
    expr = " && ".join(parts)

    def due_fn(outputs, event, only_job):
        if not outputs[output]:
            return False
        if pr_output is not None and event == "pull_request" and not outputs[pr_output]:
            return False
        if event in excluded:
            return False
        if event == "workflow_dispatch" and only_job and only_job not in allowed:
            return False
        return True

    return expr, due_fn


ONLY_JOB_MODES = ("sync-five-scopes-mac", "sync-five-scopes-win")

JOBS = {
    "updater": job("updater", "updater"),
    "updater-win": job("updater-win", "updater_win"),
    "updater-win-sfx": job("updater-win-sfx", "updater_win_sfx", "schedule", pr_output="updater_win_sfx_pr"),
    "win-installer-smoke": job("win-installer-smoke", "installer", "pull_request"),
    "native-ui": job("native-ui", "ui_mac", pr_output="ui_mac_pr", only_aliases=("browser-mac", "sync-five-scopes-mac")),
    "native-ui-offline": job("native-ui-offline", "ui_offline"),
    "native-ui-win": job("native-ui-win", "ui_win", pr_output="ui_win_pr", only_aliases=("browser-win", "sync-five-scopes-win")),
    "browser-mac": job("browser-mac", "browser", "pull_request", only_aliases=("sync-five-scopes-mac",)),
    "browser-win": job("browser-win", "browser", "pull_request", only_aliases=("sync-five-scopes-win",)),
    "patch-cold-check": job("patch-cold-check", "patch_cold"),
    "mobile": job("mobile", "mobile"),
}


def judge(needs, event, schedule_cron=""):
    """Return (ok, report lines)."""
    lines, ok = [], True

    def bad(msg):
        nonlocal ok
        ok = False
        lines.append("FAIL  " + msg)

    want_jobs = {"changes", *JOBS}
    if set(needs) != want_jobs:
        bad(f"needs {sorted(needs)} differ from the judged jobs {sorted(want_jobs)}")
        return ok, lines
    changes = needs["changes"]
    if changes.get("result") != "success":
        bad(f"changes: result {changes.get('result')!r} (the classification must succeed)")
        return ok, lines
    raw = changes.get("outputs") or {}
    outputs = {}
    for name in OUTPUTS:
        value = raw.get(name)
        if value not in ("true", "false"):
            bad(f"changes: output {name}={value!r} (must be 'true' or 'false')")
        outputs[name] = value == "true"
    only_job = raw.get("only_job", "")
    if not isinstance(only_job, str):
        bad(f"changes: output only_job={only_job!r} (must be a string)")
        only_job = ""
    if event not in ("pull_request", "merge_group", "push", "schedule", "workflow_dispatch"):
        bad(f"unknown event {event!r}")
    if event != "workflow_dispatch" and only_job:
        bad(f"{event} must not set only_job={only_job!r}")
    if event == "workflow_dispatch" and only_job and only_job not in JOBS and only_job not in ONLY_JOB_MODES:
        bad(f"workflow_dispatch unknown only_job={only_job!r}")
    if event == "schedule":
        if schedule_cron == "47 */4 * * *":
            patrol_on = ("ui_mac", "ui_win", "browser", "leak_long")
            if not all(outputs[k] for k in patrol_on) or any(outputs[k] for k in OUTPUTS if k not in patrol_on):
                bad("schedule 47 */4 * * * must select only full patrol jobs (ui_mac, ui_win, browser, leak_long)")
        elif any(outputs[k] for k in ("updater", "updater_win_sfx", "updater_win_sfx_pr", "updater_mac", "browser", "browser_full", "run_extended_smoke", "leak_long", "ui_mac_pr", "ui_win_pr", "mobile")):
            bad("schedule may only select cache jobs")
    if outputs.get("browser_full") and not outputs.get("browser"):
        bad("changes: browser_full=true requires browser=true")
    if outputs.get("run_extended_smoke") and not outputs.get("browser_full"):
        bad("changes: run_extended_smoke=true requires browser_full=true")
    if outputs.get("ui_mac_pr") and not outputs.get("ui_mac"):
        bad("changes: ui_mac_pr=true requires ui_mac=true")
    if outputs.get("ui_win_pr") and not outputs.get("ui_win"):
        bad("changes: ui_win_pr=true requires ui_win=true")
    if outputs.get("updater_win_sfx_pr") and not outputs.get("updater_win_sfx"):
        bad("changes: updater_win_sfx_pr=true requires updater_win_sfx=true")
    if outputs.get("updater_win_updater") and not outputs.get("updater_win"):
        bad("changes: updater_win_updater=true requires updater_win=true")
    if outputs.get("updater_win_sync") and not outputs.get("updater_win"):
        bad("changes: updater_win_sync=true requires updater_win=true")
    if outputs.get("updater_win") and not (outputs.get("updater_win_updater") or outputs.get("updater_win_sync")):
        bad("changes: updater_win=true requires updater_win_updater=true or updater_win_sync=true")
    if event in ("push", "schedule") and outputs.get("updater_win") and not (outputs.get("updater_win_updater") and outputs.get("updater_win_sync")):
        bad(f"changes: {event} with updater_win=true requires both updater_win_updater=true and updater_win_sync=true")
    if event == "workflow_dispatch" and not all(outputs.values()):
        bad("workflow_dispatch must select the full matrix")
    if not ok:
        return ok, lines
    suffix = f" only_job={only_job}" if only_job else ""
    lines.append("ok    changes: success (" + " ".join(f"{k}={raw[k]}" for k in OUTPUTS) + suffix + ")")
    for job_name, (_, due_fn) in JOBS.items():
        result = needs[job_name].get("result")
        due = due_fn(outputs, event, only_job)
        if due and result == "success":
            lines.append(f"ok    {job_name}: success")
        elif due:
            bad(f"{job_name}: due, result {result!r}")
        elif result == "skipped":
            lines.append(f"ok    {job_name}: skipped as planned")
        else:
            bad(f"{job_name}: not due, result {result!r} (integration-required.py out of date with ci.yml?)")
    return ok, lines


def main(argv):
    if argv[1:] == ["--spec"]:
        print(json.dumps({job: spec[0] for job, spec in JOBS.items()}))
        return 0
    try:
        needs = json.loads(os.environ.get("NEEDS_JSON", ""))
    except ValueError as exc:
        print(f"FAIL  NEEDS_JSON is not JSON: {exc}")
        return 1
    if not isinstance(needs, dict) or not all(isinstance(v, dict) for v in needs.values()):
        print("FAIL  NEEDS_JSON must map job ids to objects")
        return 1
    event = os.environ.get("EVENT_NAME", "")
    draft = os.environ.get("PR_DRAFT", "") == "true"
    schedule_cron = os.environ.get("SCHEDULE_CRON", "")
    ok, lines = judge(needs, event, schedule_cron=schedule_cron)
    head = f"Integration Required ({event}{', draft' if draft else ''}): {'PASS' if ok else 'FAIL'}"
    report = "\n".join([head, *lines])
    print(report)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as f:
            f.write("```\n" + report + "\n```\n")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
