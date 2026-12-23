"""In-launch default native GPU checks (equivalent to e2e-real-engine.mjs --address-panel)."""
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
from socketserver import ThreadingTCPServer
import subprocess
import sys
from threading import Thread
import time

import psutil

NEW_TAB_SETTLE_SECONDS = 0.35
RESIDUAL_POLL_TIMEOUT_SECONDS = 4.0
RESIDUAL_POLL_INTERVAL_SECONDS = 0.2
_ROOT_DIR = Path(__file__).resolve().parents[3]
_FORBIDDEN_PREFIXES = ("--zan-invar-ui", "--zan-shell-dir")
_IGNORING_HELPERS = ("crashpad_handler", "chrome_crashpad_handler", "zan-updater")


def assert_zero_zan_ui_switches(launch_args):
    for arg in launch_args:
        if not isinstance(arg, str):
            continue
        for prefix in _FORBIDDEN_PREFIXES:
            if arg == prefix or arg.startswith(prefix + "="):
                raise RuntimeError(f"FORBIDDEN_ZAN_UI_SWITCH: default native GPU E2E must not pass {arg}")


def verify_host_binary(exe, lib=None, *, platform=None):
    target_platform = platform or ("darwin" if sys.platform == "darwin" else "win32" if sys.platform == "win32" else sys.platform)
    script = (
        "import { assertNativeGpuHost, assertNativeInvarLib } from './scripts/release/native-host-check.mjs';"
        "const [exe, lib, plat] = process.argv.slice(1);"
        "assertNativeGpuHost(exe, plat);"
        "if (lib) assertNativeInvarLib(lib, plat);"
    )
    subprocess.run(
        ["node", "--input-type=module", "-e", script, str(exe), str(lib) if lib else "", target_platform],
        cwd=_ROOT_DIR,
        check=True,
    )


def assert_no_zan_shell_targets(targets, stage):
    bad = [
        t for t in targets
        if isinstance(t.get("url"), str) and t["url"].startswith("chrome://zan-shell.top-chrome")
    ]
    if bad:
        raise RuntimeError(f"{stage}: expected 0 legacy React zan-shell WebUI targets, got {len(bad)}")


def _page_map(targets, label):
    result = {}
    for t in targets:
        if not isinstance(t, dict) or t.get("type") != "page":
            continue
        tid = t.get("targetId")
        if not isinstance(tid, str) or not tid.strip():
            raise RuntimeError(f"INVALID_TARGETS: {label} page target missing non-empty targetId")
        if tid in result:
            raise RuntimeError(f"INVALID_TARGETS: duplicate page targetId {tid} in {label}")
        result[tid] = t
    return result


def _is_valid_window_id(value):
    return isinstance(value, int) and not isinstance(value, bool)


def assert_exact_new_tab_timeline(
    before_targets,
    snapshots,
    created_target_ids,
    destroyed_target_ids,
    expected_window_id,
    window_id_by_target,
):
    if not _is_valid_window_id(expected_window_id):
        raise RuntimeError(f"INVALID_WINDOW_BINDING: invalid expected_window_id {expected_window_id!r}")
    before = _page_map(before_targets, "before")
    if not before:
        raise RuntimeError("INVALID_TARGETS: before snapshot has 0 page targets")

    created_set = {tid for tid in created_target_ids if tid not in before}
    if len(created_set) != 1:
        raise RuntimeError(
            f"NEW_TAB_ATTRIBUTION: expected strictly 1 new page target created, got {sorted(created_set)}"
        )
    added_id = next(iter(created_set))
    destroyed_before_add = {tid for tid in destroyed_target_ids if tid in before}
    if destroyed_before_add:
        raise RuntimeError(
            f"NEW_TAB_ATTRIBUTION: pre-existing page target(s) destroyed: {sorted(destroyed_before_add)}"
        )
    if added_id in destroyed_target_ids:
        raise RuntimeError(f"NEW_TAB_ATTRIBUTION: newly created page target {added_id} was destroyed")

    if not snapshots:
        raise RuntimeError("NEW_TAB_ATTRIBUTION: missing post-trigger target snapshots")

    for index, snap in enumerate(snapshots):
        current = _page_map(snap, f"snapshot[{index}]")
        missing = sorted(set(before) - set(current))
        extra = sorted(set(current) - set(before) - {added_id})
        if missing:
            raise RuntimeError(f"NEW_TAB_ATTRIBUTION: snapshot[{index}] lost baseline target(s): {missing}")
        if extra:
            raise RuntimeError(f"NEW_TAB_ATTRIBUTION: snapshot[{index}] saw unexpected target(s): {extra}")

    final = _page_map(snapshots[-1], "final")
    if set(final) != (set(before) | {added_id}):
        raise RuntimeError(
            f"NEW_TAB_ATTRIBUTION: expected final page count {len(before) + 1}, got {len(final)}"
        )
    actual_win = window_id_by_target.get(added_id)
    if actual_win != expected_window_id:
        raise RuntimeError(
            f"INVALID_WINDOW_BINDING: new target {added_id} opened in window {actual_win!r}, "
            f"expected {expected_window_id!r}"
        )
    return {
        "before": len(before),
        "after": len(final),
        "delta": len(final) - len(before),
        "addedTargetId": added_id,
        "windowId": expected_window_id,
    }


def _start_fixture_server():
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            page = "docs" if "page=docs" in self.path else "home"
            body = (
                f"<!doctype html><html><head><title>Zan Native E2E - {page}</title></head>"
                f'<body style="font-family:system-ui;padding:24px">'
                f'<h1 id="heading">Zan Native GPU {page}</h1>'
                f'<p id="marker">{page}</p></body></html>'
            ).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format, *args):
            return

    server = ThreadingTCPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    thread = Thread(target=server.serve_forever, args=(0.05,), daemon=True)
    thread.start()
    return server, thread, server.server_address[1]


def verify_in_launch(browser, until, original_id, *, restore, invoke_new_tab=None):
    t0 = time.monotonic()
    targets_before = browser.cdp("Target.getTargets")["targetInfos"]
    assert_no_zan_shell_targets(targets_before, "before e2e")
    win_info = browser.cdp("Browser.getWindowForTarget", targetId=original_id)
    expected_window_id = win_info.get("windowId")
    if not _is_valid_window_id(expected_window_id):
        raise RuntimeError(f"INVALID_WINDOW_BINDING: Browser.getWindowForTarget returned {win_info!r}")

    server, worker, port = _start_fixture_server()
    start_url = f"http://127.0.0.1:{port}/?page=home"
    next_url = f"http://127.0.0.1:{port}/?page=docs"
    runtime_errors = []
    created_ids = []
    destroyed_ids = []
    tracking_targets = False
    was_discovering = bool(getattr(browser, "discover_targets", False))
    discover_started = False
    session = None
    added_id = None

    def on_event(msg):
        method = msg.get("method")
        params = msg.get("params") or {}
        if method == "Runtime.exceptionThrown" and msg.get("sessionId") == session:
            details = params.get("exceptionDetails") or {}
            runtime_errors.append(details.get("text") or "exception")
        elif tracking_targets and method == "Target.targetCreated":
            info = params.get("targetInfo") or {}
            if info.get("type") == "page" and isinstance(info.get("targetId"), str):
                created_ids.append(info["targetId"])
        elif tracking_targets and method == "Target.targetDestroyed":
            tid = params.get("targetId")
            if isinstance(tid, str):
                destroyed_ids.append(tid)

    browser.event_handlers.append(on_event)
    try:
        session = browser.cdp("Target.attachToTarget", targetId=original_id, flatten=True)["sessionId"]
        browser.cdp("Runtime.enable", session=session)
        browser.cdp("Page.enable", session=session)

        def eval_marker():
            res = browser.cdp(
                "Runtime.evaluate",
                session=session,
                expression="document.getElementById('marker')?.textContent || ''",
                returnByValue=True,
            )
            return (res.get("result") or {}).get("value") or ""

        browser.cdp("Page.navigate", session=session, url=start_url)
        until("initial e2e fixture DOM", lambda: eval_marker() == "home", browser.proc, seconds=10)
        browser.control("Address Bar", control_type="Button")
        browser.control("New Tab", control_type="Button")
        until("Zan Native E2E - home", lambda: browser.desktop.find("Zan Native E2E - home"), browser.proc, seconds=10)

        browser.cdp("Page.navigate", session=session, url=next_url)
        until("navigated e2e fixture DOM", lambda: eval_marker() == "docs", browser.proc, seconds=10)
        if runtime_errors:
            raise RuntimeError(f"Uncaught runtime exceptions on fixture page: {runtime_errors!r}")
        until("Zan Native E2E - docs", lambda: browser.desktop.find("Zan Native E2E - docs"), browser.proc, seconds=10)

        before_action = browser.cdp("Target.getTargets")["targetInfos"]
        before_ids = {t["targetId"] for t in before_action if t.get("type") == "page"}
        browser.cdp("Target.setDiscoverTargets", discover=True)
        discover_started = True
        tracking_targets = True
        if invoke_new_tab is not None:
            invoke_new_tab()
        else:
            browser.click("New Tab", control_type="Button", invoke=True)
            until("Omnibox Suggestions", lambda: browser.desktop.find("Omnibox Suggestions"), browser.proc, seconds=10)
            browser.desktop.text(start_url)
            if sys.platform == "darwin":
                browser.desktop.key(36)
            else:
                browser.desktop.shortcut("{ENTER}")

        snapshots = []

        def saw_new_target():
            snap = browser.cdp("Target.getTargets")["targetInfos"]
            snapshots.append(snap)
            return any(t.get("type") == "page" and t.get("targetId") not in before_ids for t in snap)

        until("exact +1 page target from New Tab", saw_new_target, browser.proc, seconds=10)
        time.sleep(NEW_TAB_SETTLE_SECONDS)
        snapshots.append(browser.cdp("Target.getTargets")["targetInfos"])
        tracking_targets = False

        all_new_ids = {
            t["targetId"]
            for snap in snapshots
            for t in snap
            if t.get("type") == "page" and t.get("targetId") not in before_ids
        }
        observed_created = list(dict.fromkeys([*created_ids, *sorted(all_new_ids)]))
        window_id_by_target = {}
        for tid in observed_created:
            if tid not in destroyed_ids:
                window_id_by_target[tid] = browser.cdp("Browser.getWindowForTarget", targetId=tid).get("windowId")

        action = assert_exact_new_tab_timeline(
            before_action, snapshots, observed_created, destroyed_ids, expected_window_id, window_id_by_target
        )
        added_id = action["addedTargetId"]

        until(
            "address submitted to newly created tab",
            lambda: any(
                t.get("targetId") == added_id and t.get("url") == start_url
                for t in browser.cdp("Target.getTargets")["targetInfos"]
            ),
            browser.proc,
            seconds=10,
        )
        targets_after = browser.cdp("Target.getTargets")["targetInfos"]
        assert_no_zan_shell_targets(targets_after, "after e2e")
        print(
            f"[e2e-inline] ok zanShellTargets=0 newTab={json.dumps(action)} "
            f"ms={(time.monotonic() - t0) * 1000:.0f}",
            flush=True,
        )
    finally:
        if discover_started and not was_discovering:
            try:
                browser.cdp("Target.setDiscoverTargets", discover=False)
            except Exception:
                pass
        if on_event in browser.event_handlers:
            browser.event_handlers.remove(on_event)
        if session is not None:
            try:
                browser.cdp("Target.detachFromTarget", sessionId=session)
            except Exception:
                pass
        if added_id is not None:
            try:
                browser.cdp("Target.closeTarget", targetId=added_id)
                until(
                    "closed e2e new tab",
                    lambda: (
                        [t["targetId"] for t in browser.cdp("Target.getTargets")["targetInfos"] if t.get("type") == "page"]
                        == [original_id]
                    ),
                    browser.proc,
                    seconds=10,
                )
            except Exception:
                pass
        server.shutdown()
        worker.join()
    restore()


def _is_ignorable_helper(name, cmdline):
    args_text = " ".join(cmdline) if cmdline else ""
    if "--type=" in args_text or "--remote-debugging-port=" in args_text:
        return False
    base = (name or "").strip().lower()
    if base.endswith(".exe"):
        base = base[:-4]
    if base in _IGNORING_HELPERS:
        return True
    if cmdline:
        exec_base = Path(cmdline[0]).name.lower()
        if exec_base.endswith(".exe"):
            exec_base = exec_base[:-4]
        if exec_base in _IGNORING_HELPERS:
            return True
    return False


def _normalize_path(value):
    s = value.strip().replace("\\", "/")
    if len(s) > 1 and not (len(s) == 3 and s[1:3] == ":/"):
        s = s.rstrip("/")
    return s.lower() if sys.platform == "win32" else s


def _matches_profile(cmdline, norm_profile):
    if not norm_profile or not cmdline:
        return False
    for index, arg in enumerate(cmdline):
        if arg.startswith("--user-data-dir="):
            if _normalize_path(arg.split("=", 1)[1]) == norm_profile:
                return True
        elif arg == "--user-data-dir" and index + 1 < len(cmdline):
            if _normalize_path(cmdline[index + 1]) == norm_profile:
                return True
    return False


def _get_pgid(pid):
    if sys.platform == "win32":
        return None
    try:
        return os.getpgid(pid)
    except OSError:
        return None


def capture_process_tree(root_pid, *, dedicated_pgid=False):
    root = psutil.Process(root_pid)
    root_pgid = _get_pgid(root_pid) if dedicated_pgid else None
    runner_pgid = _get_pgid(os.getpid())
    has_pgid = root_pgid is not None and root_pgid > 0 and root_pgid != runner_pgid
    members = {}
    total_rss = 0
    for proc in [root, *root.children(recursive=True)]:
        try:
            ctime = proc.create_time()
            rss = proc.memory_info().rss
            members[proc.pid] = (ctime, proc.name(), proc.cmdline())
            total_rss += rss
        except (psutil.NoSuchProcess, psutil.AccessDenied):
            continue
    if has_pgid:
        for proc in psutil.process_iter(["pid", "name"]):
            pid = proc.info["pid"]
            if pid in members or _get_pgid(pid) != root_pgid:
                continue
            try:
                ctime = proc.create_time()
                rss = proc.memory_info().rss
                members[pid] = (ctime, proc.info["name"] or "", proc.cmdline())
                total_rss += rss
            except (psutil.NoSuchProcess, psutil.AccessDenied):
                continue
    if root_pid not in members:
        raise RuntimeError(f"INVALID_TELEMETRY: root PID {root_pid} missing from process snapshot")
    if not members or total_rss <= 0:
        raise RuntimeError(f"INVALID_TELEMETRY: invalid process tree rss={total_rss} count={len(members)}")
    return {
        "rootPid": root_pid,
        "rootPgid": root_pgid if has_pgid else None,
        "procCount": len(members),
        "rssMB": round(total_rss / (1024 * 1024), 1),
        "members": {pid: ctime for pid, (ctime, _name, _cmd) in members.items()},
    }


def wait_no_residuals(snapshot, profile_dir, *, timeout=RESIDUAL_POLL_TIMEOUT_SECONDS, interval=RESIDUAL_POLL_INTERVAL_SECONDS):
    root_pgid = snapshot.get("rootPgid")
    runner_pid = os.getpid()
    norm_profile = _normalize_path(str(Path(profile_dir).resolve()))
    deadline = time.monotonic() + timeout
    while True:
        residual_browser = []
        residual_helpers = []
        for proc in psutil.process_iter(["pid", "name"]):
            pid = proc.info["pid"]
            if pid == runner_pid:
                continue
            try:
                ctime = proc.create_time()
                cmdline = proc.cmdline()
            except (psutil.NoSuchProcess, psutil.AccessDenied):
                continue
            identity_match = pid in snapshot["members"] and abs(ctime - snapshot["members"][pid]) < 0.05
            pgid_match = root_pgid is not None and _get_pgid(pid) == root_pgid
            profile_match = _matches_profile(cmdline, norm_profile)
            if not (identity_match or pgid_match or profile_match):
                continue
            name = proc.info["name"] or ""
            if _is_ignorable_helper(name, cmdline):
                residual_helpers.append((pid, name, _get_pgid(pid)))
            else:
                residual_browser.append((pid, name))
        if not residual_browser:
            helper_in_pgid = root_pgid is not None and any(h[2] == root_pgid for h in residual_helpers)
            status = (
                "UNVERIFIED_NO_JOB_OBJECT"
                if root_pgid is None
                else "ORIGINAL_PGID_CLEARED"
                if not helper_in_pgid
                else "ORIGINAL_PGID_HELPERS_ONLY"
            )
            print(
                f"[e2e-inline] telemetry procCount={snapshot['procCount']} rssMB={snapshot['rssMB']} "
                f"residualStatus={status} helpers={len(residual_helpers)}",
                flush=True,
            )
            return status
        if time.monotonic() >= deadline:
            raise RuntimeError(
                f"RESIDUAL_PROCESS_TREE: {len(residual_browser)} browser process(es) still alive: {residual_browser}"
            )
        time.sleep(interval)
