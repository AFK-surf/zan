#!/usr/bin/env python3
"""Judge the Integration Required job of .github/workflows/ci.yml: one stable check for the branch ruleset.

It passes only when `changes` succeeded with a well-formed classification, every job the classification switches on
ended in success, and every other job was skipped as planned. A failure, a cancellation, a job skipped although it
was due, or a job that ran although it was not due (this table out of date with ci.yml) fails it.

Inputs (environment): NEEDS_JSON (`toJSON(needs)`), EVENT_NAME (github.event_name), PR_DRAFT
(github.event.pull_request.draft; empty outside pull requests). `--spec` prints {job: if-expression} so
test-classify-ci-changes.sh can hold this table to ci.yml. Standard library only.
"""
import json
import os
import sys

OUTPUTS = ("updater", "updater_win", "installer", "ui", "browser", "leak_long", "sidebar_cold")

# One definition for both --spec and the gate. Ready and draft PRs use the same Linux checks.
def job(output, *excluded):
    expr = f"needs.changes.outputs.{output} == 'true'"
    for event in excluded:
        expr += f" && github.event_name != '{event}'"
    return expr, lambda outputs, event: outputs[output] and event not in excluded


JOBS = {
    "updater": job("updater"),
    "updater-win": job("updater_win", "pull_request"),
    "updater-win-sfx": job("updater_win", "pull_request", "schedule"),
    "win-installer-smoke": job("installer", "pull_request"),
    "native-ui": job("ui", "pull_request"),
    "native-ui-offline": job("ui", "pull_request", "schedule"),
    "native-ui-win": job("ui", "pull_request"),
    "browser-mac": job("browser", "pull_request", "schedule"),
    "browser-win": job("browser", "pull_request", "schedule"),
    "sidebar-cold-inputs": job("sidebar_cold"),
}


def judge(needs, event):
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
    if event not in ("pull_request", "merge_group", "push", "schedule", "workflow_dispatch"):
        bad(f"unknown event {event!r}")
    if event == "schedule" and any(outputs[k] for k in ("updater", "browser", "leak_long")):
        bad("schedule may only select cache jobs")
    if event == "workflow_dispatch" and not all(outputs.values()):
        bad("workflow_dispatch must select the full matrix")
    if not ok:
        return ok, lines
    lines.append("ok    changes: success (" + " ".join(f"{k}={raw[k]}" for k in OUTPUTS) + ")")
    for job, (_, due_fn) in JOBS.items():
        result = needs[job].get("result")
        due = due_fn(outputs, event)
        if due and result == "success":
            lines.append(f"ok    {job}: success")
        elif due:
            bad(f"{job}: due, result {result!r}")
        elif result == "skipped":
            lines.append(f"ok    {job}: skipped as planned")
        else:
            bad(f"{job}: not due, result {result!r} (integration-required.py out of date with ci.yml?)")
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
    ok, lines = judge(needs, event)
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
