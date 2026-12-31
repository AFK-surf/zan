#!/usr/bin/env bash
# Dual-platform (iOS Simulator & Android Emulator) deterministic cold-kill smoke harness
# for Zan Mobile hosts with a shared mechanical assertion engine.
#
# Usage:
#   bash mobile/scripts/sim-smoke.sh --self-test
#   bash mobile/scripts/sim-smoke.sh --ios-sim --app <path/to/Zan.app> [--udid <udid>] [--bundle-id surf.afk.zan] --out-dir <dir>
#   bash mobile/scripts/sim-smoke.sh --android-apk --apk <path/to/app-debug.apk> [--avd shot36] [--serial emulator-5554] [--app-id surf.afk.zan] [--emulator-arg <arg>]... --out-dir <dir>
set -euo pipefail

MIN_ANDROID_WEBVIEW_MAJOR=133
PAGE_A_TITLE="Zan Smoke Page A"
PAGE_B_TITLE="Zan Smoke Page B"
INCOG_TITLE="Zan Secret Incognito"
TACTILE_SETTINGS_HEADER_RE='^(?:[‹«<]\s*)?settings$'
TACTILE_STYLE_OPTION_RE='^(?:[✓✔•○◯]\s*)?tactile(?:\s*[✓✔])?$'

ROUNDS=1
MODE=""
TACTILE_MODE=0
APP_PATH=""
APK_PATH=""
OUT_DIR=""
IOS_UDID=""
IOS_BUNDLE_ID="surf.afk.zan"
ANDROID_AVD="shot36"
ANDROID_SERIAL=""
ANDROID_APP_ID="surf.afk.zan"
EMULATOR_EXTRA_ARGS=()
AB_INPUT_PATH=""
AB_THRESHOLD_MS=""
AB_FORMAT="both"
AB_JSON_OUT=""
AB_SPEC_PAIRS=5

# Explicitly initialize all cleanup/state variables so nothing leaks from env.
HTTP_SERVER_PID=""
STARTED_EMU_PID=""
STARTED_EMU_SERIAL=""
CONFIRMED_OWNED_EMU=0
ANDROID_ACTIVE_SERIAL=""
SMOKE_PORT=""
WROTE_WEBVIEW_CMDLINE=0
PREV_WEBVIEW_CMDLINE_B64=""
HAD_PREV_WEBVIEW_CMDLINE=0
CREATED_REVERSE_PORT=""
SAVED_DEFAULT_IME=""
DISABLED_IMES=()
PREV_SHOW_IME_HARD_KB=""
LOCK_DIR=""
CREATED_IOS_UDID=""
IOS_ACTIVE_UDID=""
IOS_LOG_START_TS=""
TMP_WORK=""
PICKED_EMU_PORT=""

usage() {
  cat <<'EOF'
Usage:
  sim-smoke.sh --self-test
  sim-smoke.sh --ios-sim --app <path/to/Zan.app> [--udid <udid>] [--bundle-id surf.afk.zan] --out-dir <dir>
  sim-smoke.sh --android-apk --apk <path/to/app-debug.apk> [--avd shot36] [--serial emulator-5554] [--app-id surf.afk.zan] [--emulator-arg <arg>]... [--emulator-args "..."] --out-dir <dir>
  sim-smoke.sh --ab-summary <raw-json|-> [--ab-threshold-ms <ms>] [--ab-format both|json|table] [--ab-json-out <path>]
  sim-smoke.sh --coldstart-ab-spec [pairs-per-dir] [--ab-threshold-ms <ms>]

Options:
  --self-test              Run offline assertion-engine unit tests (no simulator/network required).
  --ios-sim                Run deterministic iOS Simulator smoke + cold-kill restore verification.
  --android-apk            Run deterministic Android Emulator smoke + cold-kill restore verification.
  --tactile                With --ios-sim or --android-apk, run the 4-step real-page Tactile style
                           verification (Settings regular check, Edit Space Icons->Emoji swipe,
                           real local page + Page Sheet, cold-kill persistence) with zero retries.
  --ab-summary <path|->    Summarize paired bidirectional (forward A->B / reverse B->A) cold-start A/B JSON
                           (median, mean, sample SD, absolute ms delta, % delta, PASS/FAIL vs threshold).
  --ab-threshold-ms <ms>   Regression threshold in ms for --ab-summary / --coldstart-ab-spec (default: 50.0).
  --ab-format <fmt>        Output format for --ab-summary: both (default), json, or table.
  --ab-json-out <path>     Optional file path to write machine-readable --ab-summary JSON.
  --coldstart-ab-spec [N]  Print deterministic alternating N-forward / N-reverse A/B schedule & input schema (default N=5).
  --app <path>             Path to iOS Simulator .app bundle (for --ios-sim).
  --udid <udid>            Existing iOS Simulator UDID to reuse (never shut down or deleted on exit).
                           When omitted, an isolated temporary simulator is created and deleted on exit.
  --bundle-id <id>         iOS bundle identifier (default: surf.afk.zan).
  --apk <path>             Path to Android debug APK (for --android-apk).
  --avd <name>             Android AVD name when launching an emulator (default: shot36).
  --serial <serial>        Existing Android emulator serial to reuse (must match ^emulator-[0-9]+$; never killed on exit).
  --app-id <id>            Android applicationId (default: surf.afk.zan).
  --emulator-arg <arg>     Repeatable extra flag passed to Android emulator (safe, no globbing).
  --emulator-args <args>   Whitespace-separated extra flags passed to Android emulator (parsed with globbing disabled).
  --rounds <N>             Run N independent rounds (default: 1).
  --out-dir <dir>          Save summary.json and round-N directories here. Use a fresh destination.
EOF
}

run_with_timeout() {
  local secs="$1"
  shift
  if command -v timeout >/dev/null 2>&1; then
    timeout --foreground "$secs" "$@"
  elif command -v gtimeout >/dev/null 2>&1; then
    gtimeout --foreground "$secs" "$@"
  else
    python3 -c '
import subprocess, sys
secs = float(sys.argv[1])
cmd = sys.argv[2:]
try:
    sys.exit(subprocess.call(cmd, timeout=secs))
except subprocess.TimeoutExpired:
    sys.stderr.write("ERROR: command timed out after %ss: %s\n" % (secs, " ".join(cmd)))
    sys.exit(124)
' "$secs" "$@"
  fi
}

validate_identifier() {
  local label="$1"
  local val="$2"
  if [ -z "$val" ] || [[ "$val" == -* ]] || ! printf '%s' "$val" | grep -Eq '^[A-Za-z0-9._-]+$'; then
    echo "ERROR: invalid ${label} '${val}' (must match ^[A-Za-z0-9._-]+$ and not start with '-')" >&2
    exit 2
  fi
}

validate_emulator_serial() {
  local val="$1"
  if ! printf '%s' "$val" | grep -Eq '^emulator-[0-9]+$'; then
    echo "ERROR: invalid --serial '${val}' (must match ^emulator-[0-9]+$; physical devices are refused)" >&2
    exit 2
  fi
}

assert_owned_emu_alive() {
  if [ -n "$STARTED_EMU_PID" ]; then
    if ! kill -0 "$STARTED_EMU_PID" 2>/dev/null; then
      echo "FAIL: self-started emulator pid=${STARTED_EMU_PID} (${STARTED_EMU_SERIAL}) exited prematurely; refusing to touch device" >&2
      exit 1
    fi
  fi
}

cleanup() {
  local rc=$?
  set +e

  if [ -n "$HTTP_SERVER_PID" ] && [ "$HTTP_SERVER_PID" -gt 0 ] 2>/dev/null; then
    if kill -0 "$HTTP_SERVER_PID" 2>/dev/null; then
      kill "$HTTP_SERVER_PID" 2>/dev/null
      wait "$HTTP_SERVER_PID" 2>/dev/null
    fi
  fi

  # Restore Android device configuration only for devices we own (or explicitly reused)
  local can_touch_android=0
  if [ -n "$ANDROID_ACTIVE_SERIAL" ]; then
    if [ -n "$STARTED_EMU_PID" ]; then
      if [ "$CONFIRMED_OWNED_EMU" -eq 1 ] && kill -0 "$STARTED_EMU_PID" 2>/dev/null; then
        can_touch_android=1
      fi
    else
      can_touch_android=1
    fi
  fi

  if [ "$rc" -ne 0 ] && [ "$can_touch_android" -eq 1 ] && [ -n "$OUT_DIR" ] && [ -d "$OUT_DIR" ]; then
    echo "[cleanup] rc=$rc: capturing Android failure diagnostics into $OUT_DIR..." >&2
    if [ ! -f "$OUT_DIR/android-failure-logcat.log" ]; then
      capture_android_logcat "$ANDROID_ACTIVE_SERIAL" "$OUT_DIR/android-failure-logcat.log" 20 >/dev/null || true
    fi
    if [ ! -f "$OUT_DIR/android-failure-screen.png" ]; then
      run_with_timeout 15 adb -s "$ANDROID_ACTIVE_SERIAL" exec-out screencap -p > "$OUT_DIR/android-failure-screen.png" 2>/dev/null || true
    fi
    if [ ! -f "$OUT_DIR/mobile_state.failure.json" ]; then
      android_pull_state_json "$ANDROID_ACTIVE_SERIAL" "$ANDROID_APP_ID" "$OUT_DIR/mobile_state.failure.json" 2>/dev/null || true
    fi
  fi

  if [ "$can_touch_android" -eq 1 ]; then
    if [ "$WROTE_WEBVIEW_CMDLINE" -eq 1 ]; then
      if [ "$HAD_PREV_WEBVIEW_CMDLINE" -eq 1 ]; then
        if ! python3 -c 'import base64, sys; sys.stdout.buffer.write(base64.b64decode(sys.argv[1]))' "$PREV_WEBVIEW_CMDLINE_B64" | \
          run_with_timeout 10 adb -s "$ANDROID_ACTIVE_SERIAL" shell "cat > /data/local/tmp/webview-command-line && chmod 644 /data/local/tmp/webview-command-line" >/dev/null 2>&1; then
          echo "[cleanup] WARNING: failed to restore previous /data/local/tmp/webview-command-line on $ANDROID_ACTIVE_SERIAL" >&2
        fi
      else
        if ! run_with_timeout 10 adb -s "$ANDROID_ACTIVE_SERIAL" shell "rm -f /data/local/tmp/webview-command-line" >/dev/null 2>&1; then
          echo "[cleanup] WARNING: failed to remove /data/local/tmp/webview-command-line on $ANDROID_ACTIVE_SERIAL" >&2
        fi
      fi
    fi
    if [ -n "$CREATED_REVERSE_PORT" ]; then
      if [ "${TACTILE_MODE:-0}" = "1" ]; then
        if ! run_with_timeout 10 adb -s "$ANDROID_ACTIVE_SERIAL" reverse --remove "tcp:${CREATED_REVERSE_PORT}" >/dev/null 2>&1; then
          echo "[cleanup] WARNING: failed to remove adb reverse tcp:${CREATED_REVERSE_PORT} on $ANDROID_ACTIVE_SERIAL" >&2
        fi
        local rev_list=""
        if ! rev_list="$(run_with_timeout 10 adb -s "$ANDROID_ACTIVE_SERIAL" reverse --list 2>/dev/null)"; then
          echo "[cleanup] WARNING: failed to verify adb reverse --list on $ANDROID_ACTIVE_SERIAL after removing tcp:${CREATED_REVERSE_PORT}" >&2
        elif printf '%s\n' "$rev_list" | adb_reverse_list_has_device_port "$CREATED_REVERSE_PORT"; then
          echo "[cleanup] WARNING: adb reverse tcp:${CREATED_REVERSE_PORT} still active on device side of $ANDROID_ACTIVE_SERIAL" >&2
        fi
      else
        run_with_timeout 10 adb -s "$ANDROID_ACTIVE_SERIAL" reverse --remove "tcp:${CREATED_REVERSE_PORT}" >/dev/null 2>&1 || true
      fi
    fi
    if [ "${#DISABLED_IMES[@]}" -gt 0 ]; then
      local dime
      for dime in "${DISABLED_IMES[@]}"; do
        run_with_timeout 10 adb -s "$ANDROID_ACTIVE_SERIAL" shell ime enable "$dime" >/dev/null 2>&1 || true
      done
    fi
    if [ -n "$SAVED_DEFAULT_IME" ] && [ "$SAVED_DEFAULT_IME" != "null" ]; then
      run_with_timeout 10 adb -s "$ANDROID_ACTIVE_SERIAL" shell ime set "$SAVED_DEFAULT_IME" >/dev/null 2>&1 || true
    fi
    if [ -n "$PREV_SHOW_IME_HARD_KB" ]; then
      if [ "$PREV_SHOW_IME_HARD_KB" = "null" ]; then
        run_with_timeout 10 adb -s "$ANDROID_ACTIVE_SERIAL" shell settings delete secure show_ime_with_hard_keyboard >/dev/null 2>&1 || true
      else
        run_with_timeout 10 adb -s "$ANDROID_ACTIVE_SERIAL" shell settings put secure show_ime_with_hard_keyboard "$PREV_SHOW_IME_HARD_KB" >/dev/null 2>&1 || true
      fi
    fi
  fi

  if [ -n "$STARTED_EMU_PID" ] && [ "$STARTED_EMU_PID" -gt 0 ] 2>/dev/null; then
    if kill -0 "$STARTED_EMU_PID" 2>/dev/null; then
      echo "[cleanup] stopping self-started Android emulator ${STARTED_EMU_SERIAL:-unknown} (pid=$STARTED_EMU_PID, confirmed=$CONFIRMED_OWNED_EMU)..."
      if [ "$CONFIRMED_OWNED_EMU" -eq 1 ] && [ -n "$STARTED_EMU_SERIAL" ]; then
        run_with_timeout 20 adb -s "$STARTED_EMU_SERIAL" emu kill >/dev/null 2>&1 || true
        sleep 2
      fi
      if kill -0 "$STARTED_EMU_PID" 2>/dev/null; then
        kill "$STARTED_EMU_PID" 2>/dev/null || true
        sleep 2
      fi
      if ps -p "$STARTED_EMU_PID" >/dev/null 2>&1; then
        kill -9 "$STARTED_EMU_PID" 2>/dev/null || true
      fi
      ps -p "$STARTED_EMU_PID" >/dev/null 2>&1 && echo "[cleanup] WARNING: emulator pid $STARTED_EMU_PID still alive" >&2 || true
    fi
  fi

  if [ -n "$LOCK_DIR" ] && [ -d "$LOCK_DIR" ]; then
    rmdir "$LOCK_DIR" >/dev/null 2>&1 || true
  fi

  if [ "$rc" -ne 0 ] && [ -n "$IOS_ACTIVE_UDID" ] && [ -n "$OUT_DIR" ] && [ -d "$OUT_DIR" ]; then
    echo "[cleanup] rc=$rc: capturing iOS failure diagnostics into $OUT_DIR..." >&2
    if [ ! -f "$OUT_DIR/ios-failure-screen.png" ]; then
      run_with_timeout 15 xcrun simctl io "$IOS_ACTIVE_UDID" screenshot "$OUT_DIR/ios-failure-screen.png" >/dev/null 2>&1 || true
    fi
    if [ ! -f "$OUT_DIR/ios-failure.log" ]; then
      if [ -n "$IOS_LOG_START_TS" ]; then
        run_with_timeout 20 xcrun simctl spawn "$IOS_ACTIVE_UDID" log show --style compact --start "$IOS_LOG_START_TS" \
          --predicate 'process == "Zan" OR eventMessage CONTAINS "zan_mobile" OR eventMessage CONTAINS "page_error"' \
          > "$OUT_DIR/ios-failure.log" 2>/dev/null || true
      else
        run_with_timeout 20 xcrun simctl spawn "$IOS_ACTIVE_UDID" log show --style compact --last 5m \
          --predicate 'process == "Zan" OR eventMessage CONTAINS "zan_mobile" OR eventMessage CONTAINS "page_error"' \
          > "$OUT_DIR/ios-failure.log" 2>/dev/null || true
      fi
    fi
    if [ ! -f "$OUT_DIR/mobile_state.failure.json" ]; then
      local fail_ios_data_dir fail_ios_state
      fail_ios_data_dir="$(run_with_timeout 10 xcrun simctl get_app_container "$IOS_ACTIVE_UDID" "$IOS_BUNDLE_ID" data 2>/dev/null || true)"
      if [ -n "$fail_ios_data_dir" ]; then
        fail_ios_state="$(find "$fail_ios_data_dir" -name mobile_state.json 2>/dev/null | head -n 1 || true)"
        if [ -n "$fail_ios_state" ] && [ -s "$fail_ios_state" ]; then
          cp "$fail_ios_state" "$OUT_DIR/mobile_state.failure.json" 2>/dev/null || true
        fi
      fi
    fi
  fi

  if [ -n "$CREATED_IOS_UDID" ]; then
    echo "[cleanup] shutting down and deleting ephemeral iOS simulator $CREATED_IOS_UDID..."
    run_with_timeout 30 xcrun simctl shutdown "$CREATED_IOS_UDID" >/dev/null 2>&1 || true
    run_with_timeout 30 xcrun simctl delete "$CREATED_IOS_UDID" >/dev/null 2>&1 || true
  fi

  if [ -n "$TMP_WORK" ] && [ -d "$TMP_WORK" ]; then
    rm -rf "$TMP_WORK"
  fi
  exit "$rc"
}
trap cleanup EXIT

validate_out_dir() {
  local d="$1"
  local trimmed="${d#"${d%%[![:space:]]*}"}"
  trimmed="${trimmed%"${trimmed##*[![:space:]]}"}"
  if [ -z "$trimmed" ] || [ -z "${trimmed%/}" ]; then
    echo "ERROR: invalid --out-dir '$d'" >&2
    exit 2
  fi
}

# Embedded Python helper: deterministic HTTP/HTTPS server, WebView version parser,
# mechanical assertion engine, and --self-test suite. Compatible with Python 3.9+.
# Using exec inside a subshell ensures backgrounded server PID is Python directly (no orphan).
run_py_engine_exec() {
  exec python3 - "$@" <<'PY'
import hashlib
import http.server
import json
import math
import os
import re
import socketserver
import ssl
import stat
import struct
import subprocess
import sys
import tempfile
import time
import urllib.parse
import zlib
from decimal import Decimal

MIN_WEBVIEW_MAJOR = 133

FULLWIDTH_RE = re.compile(r"[\u3000-\u303F\uFF01-\uFF60\uFFE0-\uFFE6]")
MONO_PREFIX_RE = re.compile(r"^\[mono=([0-9]+(?:\.[0-9]+)?)\]\s+")


def mono_now():
    return time.clock_gettime(time.CLOCK_MONOTONIC)
SEARCH_ENGINE_PATTERNS = (
    "google.com/search",
    "bing.com/search",
    "duckduckgo.com/?q=",
    "baidu.com/s?",
    "search.yahoo.com/search",
)

def build_log_fatal_patterns(app_id="surf.afk.zan"):
    return [
        ("FATAL EXCEPTION", re.compile(r"FATAL EXCEPTION", re.IGNORECASE)),
        ("ANR", re.compile(r"\bANR in\s+" + re.escape(app_id) + r"(?![A-Za-z0-9_.-])")),
        ("WebView profile isolation refused", re.compile(r"cannot keep the browser'?s data apart", re.IGNORECASE)),
        ("BrowserProfiles REFUSED", re.compile(r"BrowserProfiles[^\n]*REFUSED|REFUSED[^\n]*BrowserProfiles", re.IGNORECASE)),
        (
            "page_error",
            re.compile(
                r'(?:"page_error"|\bpage_error\b)\s*[:=]\s*(?!\s*(?:$|""|\'\'|none\b|null\b|ok\b|false\b|0\b|"\s*"|\'\s*\'))(?:"[^"]+"|\'[^\']+\'|\S+)',
                re.IGNORECASE,
            ),
        ),
        ("native crash signal", re.compile(r"\b(?:Fatal signal (?:6|11)|SIGSEGV|SIGABRT|EXC_BAD_ACCESS|NSInternalInconsistencyException)\b")),
        ("runtime panic", re.compile(r"\bpanic:\s+\S")),
    ]


ANDROID_RUNTIME_THREADTIME_RE = re.compile(
    r"^\d{2}-\d{2}\s+\d{2}:\d{2}:\d{2}\.\d+\s+(\d+)\s+(\d+)\s+[VDIWEFA]\s+AndroidRuntime\s*: ?(.*)$"
)
ANDROID_RUNTIME_TIME_RE = re.compile(
    r"^\d{2}-\d{2}\s+\d{2}:\d{2}:\d{2}\.\d+\s+[VDIWEFA]/AndroidRuntime\(\s*(\d+)\s*\)\s*: ?(.*)$"
)
ANDROID_RUNTIME_BRIEF_PID_RE = re.compile(
    r"^[VDIWEFA]/AndroidRuntime\(\s*(\d+)\s*\)\s*: ?(.*)$"
)
UIAUTOMATION_FATAL_RE = re.compile(r"^FATAL EXCEPTION:\s*UiAutomation\s*$")
CRASH_PROCESS_RE = re.compile(r"\bProcess:", re.IGNORECASE)
CRASH_PID_RE = re.compile(r"^PID:\s*(\d+)\s*$")
UIAUTOMATION_BAD_FD_RE = re.compile(r"^java\.lang\.RuntimeException:\s*Bad file descriptor\s*$")
UIAUTOMATION_TEARDOWN_BINDER_RE = re.compile(
    r"^\s+at\s+(?:android\.os\.BinderProxy\.transactNative\b|android\.accessibilityservice\.IAccessibilityServiceConnection\b)"
)


def parse_android_runtime_line(line):
    """Return (pid, tid_or_none, message) if line is a PID-bearing AndroidRuntime logcat entry, else None."""
    stripped = line.rstrip("\r\n")
    m = ANDROID_RUNTIME_THREADTIME_RE.match(stripped)
    if m:
        return m.group(1), m.group(2), m.group(3)
    m = ANDROID_RUNTIME_TIME_RE.match(stripped)
    if m:
        return m.group(1), None, m.group(2)
    m = ANDROID_RUNTIME_BRIEF_PID_RE.match(stripped)
    if m:
        return m.group(1), None, m.group(2)
    return None


def is_uiautomator_teardown_fatal(lines, idx, app_id="surf.afk.zan"):
    """Return True iff lines[idx] starts an AOSP uiautomator VM-teardown binder race crash block."""
    first = parse_android_runtime_line(lines[idx])
    if first is None:
        return False
    header_pid, header_tid, first_msg = first
    if not header_pid or not UIAUTOMATION_FATAL_RE.match(first_msg):
        return False

    app_id_lower = app_id.lower() if app_id else ""

    # Defensively reject if any AndroidRuntime line for header_pid anywhere in the log
    # mentions a Process: header or the target app_id.
    for ln in lines:
        parsed_any = parse_android_runtime_line(ln)
        if parsed_any is None:
            continue
        any_pid, _, any_msg = parsed_any
        if any_pid != header_pid:
            continue
        if CRASH_PROCESS_RE.search(any_msg):
            return False
        if app_id_lower and app_id_lower in any_msg.lower():
            return False

    has_matching_pid = False
    has_bad_fd = False
    has_binder_frame = False
    for j in range(idx + 1, len(lines)):
        parsed = parse_android_runtime_line(lines[j])
        if parsed is None:
            continue
        line_pid, line_tid, msg = parsed
        if line_pid != header_pid:
            continue
        if re.search(r"FATAL EXCEPTION", msg, re.IGNORECASE):
            break
        if CRASH_PROCESS_RE.search(msg):
            return False
        if app_id_lower and app_id_lower in msg.lower():
            return False
        if header_tid is not None and line_tid != header_tid:
            continue
        pid_m = CRASH_PID_RE.match(msg)
        if pid_m:
            if pid_m.group(1) != header_pid:
                return False
            has_matching_pid = True
        if UIAUTOMATION_BAD_FD_RE.match(msg):
            has_bad_fd = True
        if UIAUTOMATION_TEARDOWN_BINDER_RE.match(msg):
            has_binder_frame = True

    return has_matching_pid and has_bad_fd and has_binder_frame


EXEMPT_ANDROID_SYSTEM_PROCS = frozenset({
    "com.android.bluetooth",
    "droid.bluetooth",
})
ANDROID_LIBC_FATAL_PID_RE = re.compile(
    r"\bFatal signal (?:6|11)\b.*?\bpid\s+(\d+)\s+\(([^)]+)\)"
)
ANDROID_DEBUG_THREADTIME_RE = re.compile(
    r"^\d{2}-\d{2}\s+\d{2}:\d{2}:\d{2}\.\d+\s+(\d+)\s+\d+\s+[VDIWEFA]\s+DEBUG\s*: ?(.*)$"
)
ANDROID_DEBUG_TIME_RE = re.compile(
    r"^\d{2}-\d{2}\s+\d{2}:\d{2}:\d{2}\.\d+\s+[VDIWEFA]/DEBUG\(\s*(\d+)\s*\)\s*: ?(.*)$"
)
ANDROID_DEBUG_BRIEF_PID_RE = re.compile(
    r"^[VDIWEFA]/DEBUG\(\s*(\d+)\s*\)\s*: ?(.*)$"
)
ANDROID_DEBUG_BANNER_RE = re.compile(r"^\*{3}\s+\*{3}\s+\*{3}")
ANDROID_DEBUG_PID_RE = re.compile(r"\bpid:\s*(\d+)\b")
ANDROID_DEBUG_PROC_RE = re.compile(r"\bpid:\s*(\d+),\s*tid:\s*\d+.*?>>>\s*([^\s<]+)\s*<<<")
ANDROID_DEBUG_CMDLINE_RE = re.compile(r"^\s*Cmdline:\s*(\S+)")


def _parse_android_debug_line(line):
    stripped = line.rstrip("\r\n")
    m = ANDROID_DEBUG_THREADTIME_RE.match(stripped)
    if m:
        return m.group(1), m.group(2)
    m = ANDROID_DEBUG_TIME_RE.match(stripped)
    if m:
        return m.group(1), m.group(2)
    m = ANDROID_DEBUG_BRIEF_PID_RE.match(stripped)
    if m:
        return m.group(1), m.group(2)
    return None


def _is_exempt_android_system_proc(proc_name):
    return (proc_name or "").strip().lower() in EXEMPT_ANDROID_SYSTEM_PROCS


def _has_forbidden_crash_context(text, app_id):
    low = (text or "").lower()
    a = (app_id or "").strip().lower()
    if a and a in low:
        return True
    for tok in ("webview", "sandboxed", "dboxed_process", "<unknown>"):
        if tok in low:
            return True
    return False


def _collect_android_debug_blocks(lines, app_id):
    """Group all F DEBUG lines into logical tombstone blocks per (debug_pid, banner), ignoring interleaved non-DEBUG lines."""
    blocks = []
    active_by_pid = {}
    block_by_line = {}
    for i, ln in enumerate(lines):
        parsed = _parse_android_debug_line(ln)
        if parsed is None:
            continue
        dbg_pid, msg = parsed
        is_banner = ANDROID_DEBUG_BANNER_RE.match(msg.strip()) is not None
        if is_banner or dbg_pid not in active_by_pid:
            blk = {
                "debug_pid": dbg_pid,
                "procs": [],
                "pids": set(),
                "has_forbidden": False,
            }
            blocks.append(blk)
            active_by_pid[dbg_pid] = blk
        else:
            blk = active_by_pid[dbg_pid]
        block_by_line[i] = blk
        if _has_forbidden_crash_context(msg, app_id):
            blk["has_forbidden"] = True
        for mpid in ANDROID_DEBUG_PID_RE.finditer(msg):
            blk["pids"].add(mpid.group(1))
        mp = ANDROID_DEBUG_PROC_RE.search(msg)
        if mp:
            blk["pids"].add(mp.group(1))
            blk["procs"].append(mp.group(2))
        mc = ANDROID_DEBUG_CMDLINE_RE.match(msg)
        if mc:
            blk["procs"].append(mc.group(1))
    return blocks, block_by_line


def _pid_has_conflicting_attribution(lines, target_pid, app_id, blocks=None):
    """Return True if any libc line or logical F DEBUG tombstone block referencing target_pid has non-allowlisted or forbidden attribution."""
    pid_s = str(target_pid)
    for ln in lines:
        ml = ANDROID_LIBC_FATAL_PID_RE.search(ln)
        if ml and ml.group(1) == pid_s:
            if not _is_exempt_android_system_proc(ml.group(2)) or _has_forbidden_crash_context(ln, app_id):
                return True
    if blocks is None:
        blocks, _ = _collect_android_debug_blocks(lines, app_id)
    for blk in blocks:
        if pid_s in blk["pids"]:
            if blk["has_forbidden"] or not blk["procs"]:
                return True
            if not all(_is_exempt_android_system_proc(pr) for pr in blk["procs"]):
                return True
    return False


def is_unrelated_android_native_crash(lines, idx, app_id="surf.afk.zan"):
    """Return True iff lines[idx] is an Android native crash strictly allowlisted to known unrelated system daemons."""
    line = lines[idx]
    if _has_forbidden_crash_context(line, app_id):
        return False

    # Case 1: libc `Fatal signal 6/11 ... pid <N> (<proc>)`
    m_libc = ANDROID_LIBC_FATAL_PID_RE.search(line)
    if m_libc:
        crash_pid, crash_proc = m_libc.group(1), m_libc.group(2).strip()
        if not _is_exempt_android_system_proc(crash_proc):
            return False
        if _pid_has_conflicting_attribution(lines, crash_pid, app_id):
            return False
        return True

    # Case 2: tombstoned `F DEBUG : signal 6/11 (SIGABRT/SIGSEGV)...`
    parsed_here = _parse_android_debug_line(line)
    if parsed_here is not None:
        blocks, block_by_line = _collect_android_debug_blocks(lines, app_id)
        blk = block_by_line.get(idx)
        if blk is None or blk["has_forbidden"] or not blk["procs"]:
            return False
        if not all(_is_exempt_android_system_proc(pr) for pr in blk["procs"]):
            return False
        for tpid in blk["pids"]:
            if _pid_has_conflicting_attribution(lines, tpid, app_id, blocks=blocks):
                return False
        return True

    return False


def parse_webview_version(dumpsys_text):
    """Extract (package_name, version_str, major_int) strictly from `Current WebView package`."""
    patterns = [
        r"Current WebView package\s*\(name,\s*version\)\s*:\s*\(([^,\s\)]+),\s*([0-9]+(?:\.[0-9]+)*)\)",
        r"Current WebView package\s*:\s*([^\s(]+)\s*\(?([0-9]+(?:\.[0-9]+)*)\)?",
    ]
    for pat in patterns:
        m = re.search(pat, dumpsys_text)
        if m:
            pkg, ver = m.group(1).strip(), m.group(2).strip()
            major = int(ver.split(".", 1)[0])
            return pkg, ver, major
    return None, None, None


def check_webview_version_str(version_str, min_major=MIN_WEBVIEW_MAJOR):
    if not version_str:
        return False, "Android WebView version is missing"
    m = re.match(r"^([0-9]+)(?:\.[0-9]+)*$", version_str.strip())
    if not m:
        return False, f"Android WebView version is malformed: {version_str!r}"
    major = int(m.group(1))
    if major < min_major:
        return False, (
            f"Android WebView version {version_str} (major {major}) < required {min_major}; "
            f"BrowserProfiles isolation requires WebView >= {min_major}"
        )
    return True, f"Android WebView {version_str} (major {major} >= {min_major})"


def check_ascii_url(url):
    if not isinstance(url, str) or not url:
        return False, "URL is empty or non-string"
    if FULLWIDTH_RE.search(url):
        return False, f"URL contains full-width punctuation: {url!r}"
    for ch in url:
        code = ord(ch)
        if code < 0x21 or code > 0x7E:
            return False, f"URL contains non-ASCII or whitespace char U+{code:04X}: {url!r}"
    lower = url.lower()
    for pat in SEARCH_ENGINE_PATTERNS:
        if pat in lower:
            return False, f"URL unexpectedly navigated to search engine ({pat}): {url!r}"
    return True, "ok"


def find_forbidden_in_decoded(node, forbidden_substrings, path="$"):
    """Recursively scan decoded JSON string keys and values for forbidden substrings."""
    hits = []
    if not forbidden_substrings:
        return hits
    stack = [(path, node)]
    while stack:
        cur_path, cur = stack.pop()
        if isinstance(cur, str):
            for sub in forbidden_substrings:
                if sub and sub in cur:
                    hits.append((cur_path, sub))
        elif isinstance(cur, dict):
            for k, v in cur.items():
                if isinstance(k, str):
                    for sub in forbidden_substrings:
                        if sub and sub in k:
                            hits.append((f"{cur_path}.{k} (key)", sub))
                stack.append((f"{cur_path}.{k}", v))
        elif isinstance(cur, list):
            for idx, item in enumerate(cur):
                stack.append((f"{cur_path}[{idx}]", item))
    return hits


SYNC_LOG_FORBIDDEN_PATTERNS = (
    ("unexpected oauth2 sync request", re.compile(r"oauth2\.googleapis\.com", re.IGNORECASE)),
    ("unexpected drive sync request", re.compile(r"googleapis\.com/(?:upload/)?drive/v3", re.IGNORECASE)),
)

RELAUNCH_TXT_RE = re.compile(r'^PASS: relaunch_first_200_ms=(\d+) \(.*?"GET /page-b HTTP/1\.[01]" 200(?:\s[^)\r\n]*)?\)$')


def _required_smoke_artifacts(plat):
    req = [
        "relaunch.txt",
        "smoke-server.log",
        f"{plat}-01b-settings-sync-off.png",
        f"{plat}-02a-page-a-bottom.png",
        f"{plat}-02b-page-a-bottom-tapped.png",
        f"{plat}-06-after-relaunch.png",
        f"{plat}-07-open-to-spaces.png",
        "mobile_state.json",
        "mobile_state.after-relaunch.json",
        "mobile_state.open-to-spaces.json",
    ]
    if plat == "ios":
        req.extend([
            "ios-05-incognito.png",
            "ios-05b-incognito-background.png",
            "ios-coldstart.log",
            "ios-sim.log",
            "ios-relaunch.log",
            "ios-open-to-spaces.log",
        ])
    elif plat == "android":
        req.extend([
            "android-coldstart-logcat.log",
            "android-logcat.log",
            "android-relaunch-logcat.log",
            "android-open-to-spaces-logcat.log",
        ])
    else:
        raise ValueError(f"unknown platform for verify_required_artifacts: {plat}")
    return req


def verify_required_artifacts(plat, odir):
    """Single-source mandatory artifact validator used by both per-round and summary gates."""
    req_files = _required_smoke_artifacts(plat)
    missing = []
    relaunch_ms = None
    for rel in req_files:
        fp = os.path.join(odir, rel)
        if not os.path.isfile(fp) or os.path.getsize(fp) == 0:
            missing.append(f"{rel} (missing or empty)")
        elif rel.endswith(".png"):
            try:
                _decode_png_rgb_rows(fp)
            except Exception as exc:
                missing.append(f"{rel} (corrupt PNG: {exc})")
        elif rel == "relaunch.txt":
            with open(fp, "r", encoding="utf-8", errors="replace") as rf:
                rtxt = rf.read().strip()
            hit = RELAUNCH_TXT_RE.fullmatch(rtxt)
            if hit is None:
                missing.append(f"relaunch.txt (invalid format: {rtxt!r})")
            else:
                relaunch_ms = int(hit.group(1))
    return req_files, missing, relaunch_ms


def check_incognito_tabs_field(container, label, errors):
    if "incognito_tabs" not in container:
        return
    val = container["incognito_tabs"]
    if not isinstance(val, list):
        errors.append(f"mobile_state.json '{label}' must be an empty list, got {type(val).__name__}")
    elif len(val) > 0:
        errors.append(f"mobile_state.json leaked {len(val)} {label} entries")


def verify_artifacts(
    state_json_path,
    log_path,
    expected_tabs,
    forbidden_substrings,
    platform,
    webview_version=None,
    app_id="surf.afk.zan",
):
    """Return list of failure strings (empty list means PASS)."""
    errors = []

    if platform == "android":
        ok, msg = check_webview_version_str(webview_version)
        if not ok:
            errors.append(msg)

    parsed_ok = False
    raw_state = ""
    doc = None
    if not os.path.isfile(state_json_path):
        errors.append(f"mobile_state.json missing at {state_json_path}")
    else:
        with open(state_json_path, "r", encoding="utf-8") as f:
            raw_state = f.read()
        try:
            doc = json.loads(raw_state)
            parsed_ok = True
        except Exception as exc:
            errors.append(f"mobile_state.json is invalid JSON: {exc}")

    if parsed_ok:
        if not isinstance(doc, dict):
            errors.append("mobile_state.json root must be a JSON object")
        else:
            V1_ROOT_KEYS = ("tab_snapshot", "version", "spaces", "active_space_id", "startup_surface")
            LEGACY_TOP_KEYS = ("tabs", "archived_tabs", "active_tab_id")

            # 1. Whole-snapshot forbidden substring (raw + decoded JSON strings/keys) & top-level incognito checks
            reported_subs = set()
            for sub in forbidden_substrings:
                if sub and sub in raw_state:
                    errors.append(f"mobile_state.json leaked forbidden substring {sub!r}")
                    reported_subs.add(sub)
            for hit_path, sub in find_forbidden_in_decoded(doc, forbidden_substrings):
                if sub not in reported_subs:
                    errors.append(f"mobile_state.json leaked forbidden substring {sub!r} at {hit_path}")
                    reported_subs.add(sub)
            check_incognito_tabs_field(doc, "incognito_tabs", errors)
            top_active_id = doc.get("active_tab_id")
            if isinstance(top_active_id, str) and top_active_id.startswith("incog-"):
                errors.append(f"mobile_state.json leaked incognito active_tab_id={top_active_id!r}")

            tab_doc = None
            tabs_label = "tabs"
            archived_label = "archived_tabs"
            settings_label = "settings"

            is_v1 = any(k in doc for k in V1_ROOT_KEYS)
            if is_v1:
                # v1 MobileSpaceStore snapshot format: strictly forbid mixed legacy top-level keys
                for legacy_key in LEGACY_TOP_KEYS:
                    if legacy_key in doc:
                        errors.append(
                            f"mobile_state.json v1 snapshot must not contain legacy top-level '{legacy_key}'"
                        )
                ver = doc.get("version")
                if type(ver) is not int or ver != 1:
                    errors.append(f"mobile_state.json v1 snapshot 'version' must be integer 1, got {ver!r}")
                spaces = doc.get("spaces")
                seen_space_ids = set()
                if not isinstance(spaces, list) or len(spaces) == 0:
                    errors.append("mobile_state.json v1 snapshot 'spaces' must be a non-empty list")
                else:
                    for s_idx, sp in enumerate(spaces):
                        if not isinstance(sp, dict):
                            errors.append(f"spaces[{s_idx}] is not an object")
                            continue
                        sid = sp.get("id")
                        if not isinstance(sid, str) or not sid.strip():
                            errors.append(f"spaces[{s_idx}] has missing or empty id: {sid!r}")
                        else:
                            if sid == "space-incognito":
                                errors.append(f"mobile_state.json leaked incognito space in spaces[{s_idx}]: id={sid!r}")
                            if sid in seen_space_ids:
                                errors.append(f"spaces[{s_idx}] has duplicate space id: {sid!r}")
                            seen_space_ids.add(sid)
                        if sp.get("kind") == "incognito":
                            errors.append(f"mobile_state.json leaked incognito space in spaces[{s_idx}]: kind='incognito'")
                        if sp.get("is_incognito") is True:
                            errors.append(f"mobile_state.json leaked incognito space in spaces[{s_idx}]: is_incognito=true")

                active_space_id = doc.get("active_space_id")
                if active_space_id == "space-incognito":
                    errors.append("mobile_state.json leaked incognito active_space_id='space-incognito'")
                elif not isinstance(active_space_id, str) or not active_space_id.strip():
                    errors.append(
                        f"mobile_state.json v1 snapshot 'active_space_id' must be a non-empty string, got {active_space_id!r}"
                    )
                elif seen_space_ids and active_space_id not in seen_space_ids:
                    errors.append(
                        f"mobile_state.json v1 snapshot 'active_space_id' {active_space_id!r} not found in spaces"
                    )

                raw_tab_snap = doc.get("tab_snapshot")
                if not isinstance(raw_tab_snap, dict):
                    errors.append("mobile_state.json 'tab_snapshot' must be a JSON object")
                else:
                    tab_doc = raw_tab_snap
                    tabs_label = "tab_snapshot.tabs"
                    archived_label = "tab_snapshot.archived_tabs"
                    settings_label = "tab_snapshot.settings"
                    check_incognito_tabs_field(tab_doc, "tab_snapshot.incognito_tabs", errors)
                    snap_active_id = tab_doc.get("active_tab_id")
                    if isinstance(snap_active_id, str) and snap_active_id.startswith("incog-"):
                        errors.append(
                            f"mobile_state.json leaked incognito tab_snapshot.active_tab_id={snap_active_id!r}"
                        )
            elif "tabs" in doc:
                # Legacy flat TabManager snapshot format (strictly no v1 keys present)
                tab_doc = doc
            else:
                errors.append(
                    "mobile_state.json must contain either v1 'tab_snapshot' object or legacy top-level 'tabs' list"
                )

            if tab_doc is not None:
                if "settings" in tab_doc and not isinstance(tab_doc["settings"], dict):
                    errors.append(f"mobile_state.json '{settings_label}' must be a JSON object")
                elif isinstance(tab_doc.get("settings"), dict):
                    sync_flag = tab_doc["settings"].get("sync_feature_enabled")
                    if sync_flag is True:
                        errors.append(
                            f"mobile_state.json '{settings_label}.sync_feature_enabled' must be false on cold start, got true"
                        )
                    elif is_v1 and sync_flag is not False:
                        errors.append(
                            f"mobile_state.json '{settings_label}.sync_feature_enabled' must be explicitly false, got {sync_flag!r}"
                        )
                tabs = tab_doc.get("tabs")
                archived = tab_doc.get("archived_tabs", [])
                if not isinstance(tabs, list):
                    errors.append(f"mobile_state.json '{tabs_label}' must be a list")
                    tabs = []
                if not isinstance(archived, list):
                    errors.append(f"mobile_state.json '{archived_label}' must be a list")
                    archived = []

                seen_ids = set()
                for bucket_name, bucket in ((tabs_label, tabs), (archived_label, archived)):
                    for idx, tab in enumerate(bucket):
                        if not isinstance(tab, dict):
                            errors.append(f"{bucket_name}[{idx}] is not an object")
                            continue
                        raw_tid = tab.get("id")
                        if not isinstance(raw_tid, str) or not raw_tid.strip():
                            errors.append(f"{bucket_name}[{idx}] has missing or empty id: {raw_tid!r}")
                            tid = ""
                        else:
                            tid = raw_tid
                            if tid in seen_ids:
                                errors.append(f"{bucket_name}[{idx}] has duplicate tab id: {tid!r}")
                            seen_ids.add(tid)
                        url = tab.get("url")
                        title = tab.get("title")
                        url_s = url if isinstance(url, str) else ""
                        title_s = title if isinstance(title, str) else ""
                        if (
                            tid.startswith("incog-")
                            or tab.get("incognito") is True
                            or tab.get("space_id") == "space-incognito"
                        ):
                            errors.append(f"mobile_state.json leaked incognito tab in {bucket_name}[{idx}]: id={tid!r}")
                        ok_url, url_msg = check_ascii_url(url_s)
                        if not ok_url:
                            errors.append(f"{bucket_name}[{idx}] ({tid}) bad url: {url_msg}")
                        if not title_s.strip():
                            errors.append(f"{bucket_name}[{idx}] ({tid}) has empty title")
                        elif title_s.strip() == url_s.strip() or title_s.strip().startswith(("http://", "https://")):
                            errors.append(
                                f"{bucket_name}[{idx}] ({tid}) title is still a URL (real <title> not loaded): {title_s!r}"
                            )

                # 2. Expected normal tabs exact count, exact full URL match, and active_tab_id check
                if len(tabs) != len(expected_tabs):
                    errors.append(
                        f"expected exactly {len(expected_tabs)} normal tabs in mobile_state.json, got {len(tabs)}"
                    )
                used_indices = set()
                last_matched_id = None
                for exp_url, exp_title in expected_tabs:
                    matched = None
                    matched_idx = None
                    for idx, tab in enumerate(tabs):
                        if idx in used_indices or not isinstance(tab, dict):
                            continue
                        url_val = tab.get("url")
                        if isinstance(url_val, str) and url_val == exp_url:
                            matched = tab
                            matched_idx = idx
                            break
                    if matched is None:
                        errors.append(
                            f"expected normal tab with exact URL {exp_url!r} not found in mobile_state.json tabs"
                        )
                        last_matched_id = None
                    else:
                        used_indices.add(matched_idx)
                        tid = matched.get("id")
                        last_matched_id = tid if isinstance(tid, str) and tid.strip() else None
                        got_title = matched.get("title") if isinstance(matched.get("title"), str) else ""
                        if got_title != exp_title:
                            errors.append(
                                f"tab {tid!r} ({matched.get('url')!r}) title mismatch: "
                                f"got {got_title!r}, expected {exp_title!r}"
                            )
                if expected_tabs and last_matched_id is not None:
                    if tab_doc.get("active_tab_id") != last_matched_id:
                        errors.append(
                            f"active_tab_id mismatch: got {tab_doc.get('active_tab_id')!r}, expected {last_matched_id!r}"
                        )

    # 3. Log checks (non-empty required; zero fatal patterns)
    if log_path:
        errors.extend(_scan_fatal_log_file(log_path, platform, app_id))

    return errors


def _scan_fatal_log_file(log_path, platform, app_id="surf.afk.zan"):
    """Scan a simulator/emulator log file for non-emptiness and zero fatal or forbidden sync patterns."""
    errs = []
    if not os.path.isfile(log_path):
        return [f"log file missing at {log_path}"]
    non_ws_lines = 0
    fatal_patterns = list(build_log_fatal_patterns(app_id)) + list(SYNC_LOG_FORBIDDEN_PATTERNS)
    with open(log_path, "r", encoding="utf-8", errors="replace") as f:
        log_lines = f.readlines()
    for idx, line in enumerate(log_lines):
        lineno = idx + 1
        if line.strip():
            non_ws_lines += 1
        for label, regex in fatal_patterns:
            if regex.search(line):
                if (
                    label == "FATAL EXCEPTION"
                    and platform == "android"
                    and is_uiautomator_teardown_fatal(log_lines, idx, app_id)
                ):
                    continue
                if (
                    label == "native crash signal"
                    and platform == "android"
                    and is_unrelated_android_native_crash(log_lines, idx, app_id)
                ):
                    continue
                snippet = line.strip()[:220]
                errs.append(f"log fatal pattern [{label}] at line {lineno}: {snippet}")
                break
    if non_ws_lines == 0:
        errs.append(f"log file is empty (0 non-whitespace lines): {log_path}")
    return errs


def serve_smoke_pages(bind_host, port_file, req_log_file, tls_cert=None, tls_key=None):
    pages = {
        "/page-a": ("Zan Smoke Page A", "#0B3D91", "#FFFFFF", "ZAN SMOKE PAGE A", "Normal Tab 1 — Cold-Kill Persistence"),
        "/page-b": ("Zan Smoke Page B", "#0E6B3E", "#FFFFFF", "ZAN SMOKE PAGE B", "Normal Tab 2 — Cold-Kill Persistence"),
        "/incognito": ("Zan Secret Incognito", "#4A148C", "#FFFFFF", "ZAN SECRET INCOGNITO", "Private Tab — Must Never Persist"),
        "/tactile-demo": ("Zan Tactile Demo", "#145A32", "#FFFFFF", "ZAN TACTILE PAGE", "Real Simulator Sheet & Cold-Kill Persistence"),
    }

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            if req_log_file:
                with open(req_log_file, "a", encoding="utf-8") as lf:
                    lf.write(f"[mono={mono_now():.6f}] {self.address_string()} - {fmt % args}\n")
                    lf.flush()

        def do_GET(self):
            path = urllib.parse.urlsplit(self.path).path
            if path == "/health":
                body = b"ok\n"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if path == "/page-a-bottom-hit":
                body = b"bottom-hit-ok\n"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if path in pages:
                title, bg, fg, heading, sub = pages[path]
                if path == "/page-a":
                    html = (
                        "<!doctype html><html><head><meta charset='utf-8'>"
                        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                        f"<title>{title}</title>"
                        f"<style>html,body{{margin:0;padding:0;min-height:220vh;background:{bg};color:{fg};"
                        "font-family:-apple-system,system-ui,sans-serif;display:flex;flex-direction:column;"
                        "justify-content:space-between;text-align:center;}main{padding:48px 24px;}"
                        "h1{font-size:44px;margin:0 0 16px;letter-spacing:1px;}"
                        "p{font-size:22px;opacity:.92;margin:0;}"
                        "footer{margin:0;padding:0;width:100%;}"
                        "#bottom-action{display:block;width:100%;height:84px;border:0;margin:0;"
                        "background:#FFD600;color:#111111;font-size:22px;font-weight:700;cursor:pointer;}</style>"
                        f"</head><body><main><h1>{heading}</h1><p>{sub}</p></main>"
                        "<footer><button id='bottom-action' type='button' "
                        "onclick=\"this.textContent='BOTTOM TAPPED OK';this.style.background='#00C853';"
                        "this.style.color='#FFFFFF';fetch('/page-a-bottom-hit').catch(function(){});\">"
                        "LAST LINE TAP TARGET</button></footer></body></html>"
                    ).encode("utf-8")
                else:
                    html = (
                        "<!doctype html><html><head><meta charset='utf-8'>"
                        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                        f"<title>{title}</title>"
                        f"<style>html,body{{margin:0;height:100%;background:{bg};color:{fg};"
                        "font-family:-apple-system,system-ui,sans-serif;display:flex;align-items:center;"
                        "justify-content:center;text-align:center;}main{padding:24px;}"
                        "h1{font-size:44px;margin:0 0 16px;letter-spacing:1px;}"
                        "p{font-size:22px;opacity:.92;margin:0;}</style>"
                        f"</head><body><main><h1>{heading}</h1><p>{sub}</p></main></body></html>"
                    ).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(html)))
                self.end_headers()
                self.wfile.write(html)
                return
            self.send_response(404)
            self.end_headers()

    class ReusableTCPServer(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    with ReusableTCPServer((bind_host, 0), Handler) as httpd:
        if tls_cert and tls_key:
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(certfile=tls_cert, keyfile=tls_key)
            httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
        port = httpd.server_address[1]
        tmp_pf = port_file + ".tmp"
        with open(tmp_pf, "w", encoding="utf-8") as pf:
            pf.write(str(port) + "\n")
        os.replace(tmp_pf, port_file)
        httpd.serve_forever()


def check_request_log(req_log_path, pre_lines, expected_path, max_mono=None, read_mono=None):
    """Verify smoke-server.log recorded a fresh HTTP 200 GET for exact expected_path after pre_lines."""
    if not os.path.isfile(req_log_path):
        return False, f"smoke server request log missing at {req_log_path}", None
    with open(req_log_path, "r", encoding="utf-8", errors="replace") as f:
        lines = f.readlines()
    new_lines = lines[pre_lines:]
    pat = re.compile(r'"GET ' + re.escape(expected_path) + r' HTTP/1\.[01]"\s+200\b')
    for line in new_lines:
        if not pat.search(line):
            continue
        m_mono = MONO_PREFIX_RE.match(line)
        line_mono = float(m_mono.group(1)) if m_mono else None
        if max_mono is None:
            return True, f"server HTTP 200 request confirmed for {expected_path}: {line.strip()}", line_mono
        if line_mono is not None:
            if line_mono <= max_mono:
                return True, f"server HTTP 200 request confirmed for {expected_path}: {line.strip()}", line_mono
            continue
        if read_mono is not None and read_mono <= max_mono:
            return True, f"server HTTP 200 request confirmed for {expected_path}: {line.strip()}", None
    return (
        False,
        (
            f"no new HTTP 200 'GET {expected_path}' request recorded "
            f"(observed {len(new_lines)} new server log line(s) after line {pre_lines})"
        ),
        None,
    )


def read_new_request_lines(req_log_path, pre_lines):
    if not os.path.isfile(req_log_path):
        return None
    with open(req_log_path, "r", encoding="utf-8", errors="replace") as f:
        lines = f.readlines()
    return [ln.strip() for ln in lines[pre_lines:] if ln.strip()]


def format_tail_lines(new_lines, limit=10):
    if new_lines is None:
        return "log file missing"
    if not new_lines:
        return "no new server log lines observed"
    tail = new_lines[-limit:]
    if len(new_lines) > limit:
        prefix = f"last {len(tail)} of {len(new_lines)} new server log line(s):"
    else:
        prefix = f"observed {len(new_lines)} new server log line(s):"
    return prefix + "\n" + "\n".join(f"  {ln}" for ln in tail)


def cleanup_probe_proc(proc):
    if proc is None:
        return
    try:
        if proc.poll() is None:
            proc.kill()
    except Exception:
        pass
    try:
        proc.wait(timeout=1.0)
    except Exception:
        pass
    if proc.stdout is not None:
        try:
            proc.stdout.close()
        except Exception:
            pass


def wait_for_request_log(
    req_log_path,
    pre_lines,
    expected_path,
    timeout_sec=15.0,
    poll_ms=250.0,
    pid_check_cmd=None,
    start_mono=None,
):
    """Bounded poll of smoke-server.log for a fresh HTTP 200 GET after pre_lines.

    relaunch_first_200_ms is measured monotonically from start_mono (when provided,
    captured right before the platform launch command) or from entry into wait-request.
    The timeout budget is always measured from entry into wait-request.
    """
    start = mono_now()
    metric_start = float(start_mono) if start_mono is not None else start
    deadline = start + max(0.0, float(timeout_sec))
    poll_sec = max(0.01, float(poll_ms) / 1000.0)
    pid_miss_count = 0
    probe_proc = None
    probe_deadline = 0.0
    next_probe_at = start

    try:
        while True:
            now = mono_now()
            ok, msg, matched_mono = check_request_log(
                req_log_path, pre_lines, expected_path, max_mono=deadline, read_mono=now
            )
            if ok:
                hit_mono = matched_mono if matched_mono is not None else now
                elapsed_ms = max(0, int(round((hit_mono - metric_start) * 1000)))
                return True, f"relaunch_first_200_ms={elapsed_ms} ({msg})"
            if now >= deadline:
                elapsed_ms = max(0, int(round((now - start) * 1000)))
                new_lines = read_new_request_lines(req_log_path, pre_lines)
                return False, (
                    f"timed out after {elapsed_ms}ms (limit {timeout_sec:g}s) waiting for new HTTP 200 "
                    f"'GET {expected_path}' after line {pre_lines}; {format_tail_lines(new_lines)}"
                )

            if pid_check_cmd:
                if probe_proc is not None:
                    rc = probe_proc.poll()
                    if rc is not None:
                        out = ""
                        try:
                            out, _ = probe_proc.communicate(timeout=0.2)
                        except Exception:
                            pass
                        finally:
                            cleanup_probe_proc(probe_proc)
                            probe_proc = None
                        alive = rc == 0 and bool(out.strip())
                        if alive:
                            pid_miss_count = 0
                        else:
                            pid_miss_count += 1
                            if pid_miss_count >= 2:
                                elapsed_ms = max(0, int(round((mono_now() - start) * 1000)))
                                new_lines = read_new_request_lines(req_log_path, pre_lines)
                                return False, (
                                    f"target process is not running while waiting for HTTP 200 'GET {expected_path}' "
                                    f"after {elapsed_ms}ms; {format_tail_lines(new_lines)}"
                                )
                    elif now >= probe_deadline:
                        cleanup_probe_proc(probe_proc)
                        probe_proc = None

                if probe_proc is None and now < deadline and now >= next_probe_at:
                    try:
                        probe_proc = subprocess.Popen(
                            pid_check_cmd,
                            stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL,
                            text=True,
                        )
                        probe_deadline = min(deadline, now + 5.0)
                        next_probe_at = now + poll_sec
                    except Exception:
                        probe_proc = None
                        next_probe_at = now + poll_sec
                        pid_miss_count += 1
                        if pid_miss_count >= 2:
                            elapsed_ms = max(0, int(round((mono_now() - start) * 1000)))
                            new_lines = read_new_request_lines(req_log_path, pre_lines)
                            return False, (
                                f"target process is not running while waiting for HTTP 200 'GET {expected_path}' "
                                f"after {elapsed_ms}ms; {format_tail_lines(new_lines)}"
                            )

            sleep_for = min(poll_sec, max(0.0, deadline - mono_now()))
            if sleep_for > 0:
                time.sleep(sleep_for)
    finally:
        cleanup_probe_proc(probe_proc)


def run_wait_request_cli(argv):
    if len(argv) < 3:
        return (
            2,
            "",
            "ERROR: wait-request requires <req_log_path> <pre_lines> <expected_path> "
            "[--start-mono <sec>] [--timeout <sec>] [--poll-ms <ms>] [--pid-check <cmd...>]",
        )
    req_log_path = argv[0]
    try:
        pre_lines = int(argv[1])
    except ValueError:
        return 2, "", f"ERROR: wait-request pre_lines must be an integer, got {argv[1]!r}"
    if pre_lines < 0:
        return 2, "", f"ERROR: wait-request pre_lines must be >= 0, got {pre_lines}"
    expected_path = argv[2]
    start_mono = None
    timeout_sec = 15.0
    poll_ms = 250.0
    pid_check_cmd = None
    i = 3
    while i < len(argv):
        tok = argv[i]
        if tok == "--start-mono":
            if i + 1 >= len(argv):
                return 2, "", "ERROR: wait-request --start-mono requires a value"
            try:
                start_mono = float(argv[i + 1])
            except ValueError:
                return 2, "", f"ERROR: wait-request --start-mono must be numeric, got {argv[i + 1]!r}"
            if not math.isfinite(start_mono) or start_mono < 0:
                return 2, "", f"ERROR: wait-request --start-mono must be finite and >= 0, got {start_mono}"
            i += 2
        elif tok == "--timeout":
            if i + 1 >= len(argv):
                return 2, "", "ERROR: wait-request --timeout requires a value"
            try:
                timeout_sec = float(argv[i + 1])
            except ValueError:
                return 2, "", f"ERROR: wait-request --timeout must be numeric, got {argv[i + 1]!r}"
            if timeout_sec < 0:
                return 2, "", f"ERROR: wait-request --timeout must be >= 0, got {timeout_sec}"
            i += 2
        elif tok == "--poll-ms":
            if i + 1 >= len(argv):
                return 2, "", "ERROR: wait-request --poll-ms requires a value"
            try:
                poll_ms = float(argv[i + 1])
            except ValueError:
                return 2, "", f"ERROR: wait-request --poll-ms must be numeric, got {argv[i + 1]!r}"
            if poll_ms <= 0:
                return 2, "", f"ERROR: wait-request --poll-ms must be > 0, got {poll_ms}"
            i += 2
        elif tok == "--pid-check":
            pid_check_cmd = argv[i + 1 :]
            if not pid_check_cmd:
                return 2, "", "ERROR: wait-request --pid-check requires a command"
            break
        else:
            return 2, "", f"ERROR: unknown wait-request option: {tok}"

    ok, msg = wait_for_request_log(
        req_log_path,
        pre_lines,
        expected_path,
        timeout_sec=timeout_sec,
        poll_ms=poll_ms,
        pid_check_cmd=pid_check_cmd,
        start_mono=start_mono,
    )
    if not ok:
        return 1, "", f"FAIL: {msg}"
    return 0, f"PASS: {msg}", ""


def run_self_test():
    url_a = "http://10.0.2.2:18080/page-a"
    url_b = "http://10.0.2.2:18080/page-b"
    expected = [(url_a, "Zan Smoke Page A"), (url_b, "Zan Smoke Page B")]
    forbidden = ["/incognito", "Zan Secret Incognito", "zan-incognito"]

    def make_valid_state():
        return {
            "tabs": [
                {
                    "id": "tab-1",
                    "url": url_a,
                    "title": "Zan Smoke Page A",
                    "last_active_ms": 1798387000001,
                },
                {
                    "id": "tab-2",
                    "url": url_b,
                    "title": "Zan Smoke Page B",
                    "last_active_ms": 1798387000002,
                },
            ],
            "archived_tabs": [],
            "active_tab_id": "tab-2",
            "settings": {"open_to": "search", "search_engine": "google", "archive_after": "24h"},
            "next_id": 3,
        }

    def make_valid_v1_state():
        return {
            "version": 1,
            "spaces": [
                {
                    "id": "space-work",
                    "title": "Work",
                    "icon_key": "briefcase",
                    "kind": "regular",
                    "palette": {
                        "light": {"canvas_bg": 0xF6F7FCFF, "glow_points": [], "accent": 0x4B6BFFFF, "card_border": 0x4B6BFF38},
                        "dark": {"canvas_bg": 0x0E111AFF, "glow_points": [], "accent": 0x7895FFFF, "card_border": 0x7895FF4D},
                    },
                    "pinned_sites": [],
                },
                {
                    "id": "space-design",
                    "title": "Design",
                    "icon_key": "palette",
                    "kind": "regular",
                    "palette": {
                        "light": {"canvas_bg": 0xF4FBF9FF, "glow_points": [], "accent": 0x12A594FF, "card_border": 0x12A59438},
                        "dark": {"canvas_bg": 0x0C1716FF, "glow_points": [], "accent": 0x4CD9C4FF, "card_border": 0x4CD9C44D},
                    },
                    "pinned_sites": [{"url": "https://example.com/design", "title": "Design System"}],
                },
            ],
            "active_space_id": "space-design",
            "tab_snapshot": {
                "tabs": [
                    {
                        "id": "tab-1",
                        "url": url_a,
                        "title": "Zan Smoke Page A",
                        "last_active_ms": 1798387000001,
                        "space_id": "space-work",
                    },
                    {
                        "id": "tab-2",
                        "url": url_b,
                        "title": "Zan Smoke Page B",
                        "last_active_ms": 1798387000002,
                        "space_id": "space-design",
                    },
                ],
                "archived_tabs": [
                    {
                        "id": "tab-0",
                        "url": "http://10.0.2.2:18080/archived-doc",
                        "title": "Archived Doc",
                        "last_active_ms": 1798300000000,
                        "archived_at_ms": 1798386000000,
                        "space_id": "space-work",
                    }
                ],
                "active_tab_id": "tab-2",
                "settings": {
                    "open_to": "search",
                    "search_engine": "google",
                    "archive_after": "24h",
                    "sync_feature_enabled": False,
                },
                "next_id": 3,
            },
        }

    with tempfile.TemporaryDirectory(prefix="zan-sim-smoke-selftest-") as td:
        state_p = os.path.join(td, "mobile_state.json")
        log_p = os.path.join(td, "smoke.log")

        def write_case(state_obj, log_text):
            with open(state_p, "w", encoding="utf-8") as f:
                json.dump(state_obj, f)
            with open(log_p, "w", encoding="utf-8") as f:
                f.write(log_text)

        # 0a. Positive case (legacy flat snapshot): valid state + benign page_error=0 / empty / null / unrelated-app ANR + WebView 133
        benign_log = (
            "I/ZanMobile: started\n"
            "I/ZanMobile: page_error = 0\n"
            'I/ZanMobile: {"page_error": "", "status": "ok"}\n'
            'I/ZanMobile: {"page_error": null}\n'
            "E/ActivityManager: ANR in com.google.android.gms (com.google.android.gms/.chimera.GmsIntentOperationService)\n"
            "E/ActivityManager: ANR in surf.afk.zan.other (surf.afk.zan.other/.MainActivity)\n"
            "I/Chromium: page committed\n"
        )
        write_case(make_valid_state(), benign_log)
        errs = verify_artifacts(state_p, log_p, expected, forbidden, "android", webview_version="133.0.6943.137")
        assert not errs, f"Positive legacy case (WebView 133 boundary + benign page_error=0 + GMS ANR) failed: {errs}"
        print("[self-test] PASS positive (legacy-flat): valid 2 normal tabs + 0 incognito + benign page_error=0/null + WebView 133")

        # 0b. Positive case (v1 MobileSpaceStore snapshot): real schema (multi-space + tabs + archived_tabs + settings.open_to)
        write_case(make_valid_v1_state(), benign_log)
        errs_v1 = verify_artifacts(state_p, log_p, expected, forbidden, "ios")
        assert not errs_v1, f"Positive v1 MobileSpaceStore case failed: {errs_v1}"
        print("[self-test] PASS positive (v1-spaces): valid version=1 multi-space + tabs + archived_tabs + aligned active_space_id")

        # WebView dumpsys parser: Current trusted, Preferred-only rejected, 132/133 boundary
        pkg, ver, maj = parse_webview_version(
            "Current WebView package (name, version): (com.google.android.webview, 136.0.7103.60)\n"
        )
        assert pkg == "com.google.android.webview" and ver == "136.0.7103.60" and maj == 136
        pkg_none, ver_none, maj_none = parse_webview_version(
            "Preferred WebView package (name, version): (com.google.android.webview, 136.0.7103.60)\n"
            "versionName=136.0.7103.60\n"
        )
        assert pkg_none is None and ver_none is None and maj_none is None, "Preferred-only dumpsys must be rejected"
        print("[self-test] PASS negative (webview-preferred-only): Current missing with Preferred=136 rejected")
        ok132, _ = check_webview_version_str("132.0.6834.163")
        ok133, _ = check_webview_version_str("133.0.0.0")
        assert not ok132 and ok133, "WebView 132/133 boundary check failed"
        print("[self-test] PASS boundary (webview-132-vs-133): 132 rejected, 133 accepted")

        negatives = []

        # 1a-b. Title still URL / empty
        s = make_valid_state(); s["tabs"][0]["title"] = url_a
        negatives.append(("title-is-url", s, "clean log\n", "136.0.7103.60", "title is still a URL"))
        s = make_valid_state(); s["tabs"][1]["title"] = ""
        negatives.append(("empty-title", s, "clean log\n", "136.0.7103.60", "empty title"))

        # 2a-b. Incognito leaks
        s = make_valid_state()
        s["tabs"].append({"id": "incog-1", "url": "http://10.0.2.2:18080/incognito", "title": "Zan Secret Incognito", "last_active_ms": 1798387000003})
        negatives.append(("incognito-leak-tabs", s, "clean log\n", "136.0.7103.60", "leaked"))
        s = make_valid_state(); s["tabs"][0]["incognito"] = True
        negatives.append(("incognito-leak-flag", s, "clean log\n", "136.0.7103.60", "incognito"))

        # 3a-b. Full-width URL / search engine redirect
        s = make_valid_state(); s["tabs"][0]["url"] = "http：//10.0.2.2:18080/page-a"
        negatives.append(("fullwidth-url", s, "clean log\n", "136.0.7103.60", "full-width"))
        s = make_valid_state(); s["tabs"][0]["url"] = "https://www.google.com/search?q=http%3A%2F%2F10.0.2.2%3A18080%2Fpage-a"
        negatives.append(("search-redirect", s, "clean log\n", "136.0.7103.60", "search engine"))

        # 4a-f. Fatal log patterns + empty log
        uiautomator_teardown_block = (
            "12-28 06:18:17.000  5465  5465 D AndroidRuntime: Shutting down VM\n"
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: PID: 5465\n"
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: java.lang.RuntimeException: Bad file descriptor\n"
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: \tat android.os.BinderProxy.transactNative(Native Method)\n"
        )
        write_case(make_valid_state(), benign_log + uiautomator_teardown_block)
        errs_uiauto = verify_artifacts(state_p, log_p, expected, forbidden, "android", webview_version="136.0.7103.60")
        assert not errs_uiauto, f"Positive uiautomator teardown race case failed: {errs_uiauto}"
        print("[self-test] PASS positive (uiautomator-teardown-race): exempted AOSP uiautomator VM shutdown Bad file descriptor race")

        uiautomator_accessibility_block = (
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: PID: 5465\n"
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: java.lang.RuntimeException: Bad file descriptor\n"
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: \tat android.accessibilityservice.IAccessibilityServiceConnection$Stub$Proxy.getWindows(IAccessibilityServiceConnection.java:100)\n"
        )
        write_case(make_valid_state(), benign_log + uiautomator_accessibility_block)
        errs_uiauto_a11y = verify_artifacts(state_p, log_p, expected, forbidden, "android", webview_version="136.0.7103.60")
        assert not errs_uiauto_a11y, f"Positive uiautomator IAccessibilityServiceConnection case failed: {errs_uiauto_a11y}"
        print("[self-test] PASS positive (uiautomator-teardown-a11y): exempted AOSP uiautomator IAccessibilityServiceConnection Bad file descriptor race")

        uiautomator_interleaved_block = (
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
            "12-28 06:18:17.002  5465  5480 W IPCThreadState: Sending oneway calls to frozen process\n"
            "12-28 06:18:17.002  7777  7777 D AndroidRuntime: unrelated pid noise\n"
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: PID: 5465\n"
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: java.lang.RuntimeException: Bad file descriptor\n"
            "12-28 06:18:17.002  5465  5480 E AndroidRuntime: \tat android.os.BinderProxy.transactNative(Native Method)\n"
        )
        write_case(make_valid_state(), benign_log + uiautomator_interleaved_block)
        errs_uiauto_interleaved = verify_artifacts(state_p, log_p, expected, forbidden, "android", webview_version="136.0.7103.60")
        assert not errs_uiauto_interleaved, f"Positive uiautomator interleaved noise case failed: {errs_uiauto_interleaved}"
        print("[self-test] PASS positive (uiautomator-teardown-interleaved): exempted despite interleaved IPCThreadState/other-PID lines")

        uiautomator_time_block = (
            "12-28 06:18:17.002 E/AndroidRuntime( 5465): FATAL EXCEPTION: UiAutomation\n"
            "12-28 06:18:17.002 E/AndroidRuntime( 5465): PID: 5465\n"
            "12-28 06:18:17.002 E/AndroidRuntime( 5465): java.lang.RuntimeException: Bad file descriptor\n"
            "12-28 06:18:17.002 E/AndroidRuntime( 5465): \tat android.os.BinderProxy.transactNative(Native Method)\n"
        )
        write_case(make_valid_state(), benign_log + uiautomator_time_block)
        errs_uiauto_time = verify_artifacts(state_p, log_p, expected, forbidden, "android", webview_version="136.0.7103.60")
        assert not errs_uiauto_time, f"Positive uiautomator time-format case failed: {errs_uiauto_time}"
        print("[self-test] PASS positive (uiautomator-teardown-time-format): exempted time format with PID")

        uiautomator_brief_pid_block = (
            "E/AndroidRuntime( 5465): FATAL EXCEPTION: UiAutomation\n"
            "E/AndroidRuntime( 5465): PID: 5465\n"
            "E/AndroidRuntime( 5465): java.lang.RuntimeException: Bad file descriptor\n"
            "E/AndroidRuntime( 5465): \tat android.os.BinderProxy.transactNative(Native Method)\n"
        )
        write_case(make_valid_state(), benign_log + uiautomator_brief_pid_block)
        errs_uiauto_brief = verify_artifacts(state_p, log_p, expected, forbidden, "android", webview_version="136.0.7103.60")
        assert not errs_uiauto_brief, f"Positive uiautomator brief(PID) case failed: {errs_uiauto_brief}"
        print("[self-test] PASS positive (uiautomator-teardown-brief-pid): exempted brief format with PID")

        # iOS must never exempt AndroidRuntime uiautomator teardown blocks
        write_case(make_valid_state(), benign_log + uiautomator_teardown_block)
        errs_ios_uiauto = verify_artifacts(state_p, log_p, expected, forbidden, "ios")
        assert errs_ios_uiauto and "FATAL EXCEPTION" in " | ".join(errs_ios_uiauto), (
            f"iOS platform unexpectedly exempted AndroidRuntime uiautomator block: {errs_ios_uiauto}"
        )
        print(f"[self-test] PASS negative (log-uiautomation-ios-platform): rejected -> {errs_ios_uiauto[0]}")

        negatives.append(("log-webview-refused-msg", make_valid_state(), "E/Invar: this system's WebView cannot keep the browser's data apart\n", "136.0.7103.60", "WebView profile isolation refused"))
        negatives.append(("log-browser-profiles-refused", make_valid_state(), "W/BrowserProfiles: partition zan-default REFUSED on WebView 124\n", "136.0.7103.60", "BrowserProfiles REFUSED"))
        negatives.append(("log-fatal-exception", make_valid_state(), "E/AndroidRuntime: FATAL EXCEPTION: main\n", "136.0.7103.60", "FATAL EXCEPTION"))
        negatives.append((
            "log-uiautomation-with-app-process",
            make_valid_state(),
            (
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: Process: surf.afk.zan, PID: 5465\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: java.lang.RuntimeException: Bad file descriptor\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: \tat android.os.BinderProxy.transactNative(Native Method)\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-with-other-process",
            make_valid_state(),
            (
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: Process: com.example.other, PID: 5465\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: java.lang.RuntimeException: Bad file descriptor\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: \tat android.os.BinderProxy.transactNative(Native Method)\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-without-bad-fd",
            make_valid_state(),
            (
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: PID: 5465\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: java.lang.NullPointerException: boom\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: \tat android.os.BinderProxy.transactNative(Native Method)\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-teardown-plus-real-fatal",
            make_valid_state(),
            uiautomator_teardown_block + "12-28 06:18:18.010  6100  6100 E AndroidRuntime: FATAL EXCEPTION: main\n",
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-interleaved-then-app-process",
            make_valid_state(),
            (
                uiautomator_teardown_block
                + "12-28 06:18:17.003  9999  9999 I WindowManager: unrelated noise\n"
                + "12-28 06:18:17.004  5465  5480 E AndroidRuntime: Process: surf.afk.zan, PID: 5465\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-line11-app-frame",
            make_valid_state(),
            (
                uiautomator_teardown_block
                + "".join(
                    f"12-28 06:18:17.003  5465  5480 E AndroidRuntime: \tat android.os.Frame{k}.run(Frame.java:{k})\n"
                    for k in range(12)
                )
                + "12-28 06:18:17.004  5465  5480 E AndroidRuntime: \tat surf.afk.zan.MainActivity.onCreate(MainActivity.java:42)\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-line11-process",
            make_valid_state(),
            (
                uiautomator_teardown_block
                + "".join(
                    f"12-28 06:18:17.003  5465  5480 E AndroidRuntime: \tat android.os.Frame{k}.run(Frame.java:{k})\n"
                    for k in range(12)
                )
                + "12-28 06:18:17.004  5465  5480 E AndroidRuntime: Process: com.example.hidden, PID: 5465\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-brief-no-pid",
            make_valid_state(),
            (
                "E/AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
                "E/AndroidRuntime: PID: 5465\n"
                "E/AndroidRuntime: java.lang.RuntimeException: Bad file descriptor\n"
                "E/AndroidRuntime: \tat android.os.BinderProxy.transactNative(Native Method)\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-conflicting-pid",
            make_valid_state(),
            (
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: PID: 9999\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: PID: 5465\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: java.lang.RuntimeException: Bad file descriptor\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: \tat android.os.BinderProxy.transactNative(Native Method)\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-thread-prefix",
            make_valid_state(),
            (
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation-worker\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: PID: 5465\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: java.lang.RuntimeException: Bad file descriptor\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: \tat android.os.BinderProxy.transactNative(Native Method)\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-cross-tid-splice",
            make_valid_state(),
            (
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: PID: 5465\n"
                "12-28 06:18:17.002  5465  5481 E AndroidRuntime: java.lang.RuntimeException: Bad file descriptor\n"
                "12-28 06:18:17.002  5465  5481 E AndroidRuntime: \tat android.os.BinderProxy.transactNative(Native Method)\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-non-runtime-exception",
            make_valid_state(),
            (
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: PID: 5465\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: java.io.IOException: Bad file descriptor\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: \tat android.os.BinderProxy.transactNative(Native Method)\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append((
            "log-uiautomation-no-at-stack-frame",
            make_valid_state(),
            (
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: FATAL EXCEPTION: UiAutomation\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: PID: 5465\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: java.lang.RuntimeException: Bad file descriptor\n"
                "12-28 06:18:17.002  5465  5480 E AndroidRuntime: Caused by: android.os.BinderProxy.transactNative\n"
            ),
            "136.0.7103.60",
            "FATAL EXCEPTION",
        ))
        negatives.append(("log-anr", make_valid_state(), "E/ActivityManager: ANR in surf.afk.zan (surf.afk.zan/dev.invar.MainActivity)\n", "136.0.7103.60", "ANR"))
        negatives.append(("log-page-error", make_valid_state(), "E/ZanMobile: page_error=ERR_CONNECTION_REFUSED\n", "136.0.7103.60", "page_error"))
        negatives.append(("log-page-error-json", make_valid_state(), 'E/ZanMobile: {"page_error":"ERR_FAILED"}\n', "136.0.7103.60", "page_error"))
        negatives.append(("log-empty", make_valid_state(), "   \n", "136.0.7103.60", "log file is empty"))

        # 5. Android WebView version < 133
        negatives.append(("webview-too-old-124", make_valid_state(), "clean log\n", "124.0.6367.219", "< required 133"))
        negatives.append(("webview-too-old-132", make_valid_state(), "clean log\n", "132.0.6834.163", "< required 133"))

        # 6a-g. Exact count, active_tab_id, JSON null, missing/empty/duplicate id, exact URL origin & path
        s = make_valid_state()
        s["tabs"].append({"id": "tab-3", "url": "http://10.0.2.2:18080/page-c", "title": "Extra Tab", "last_active_ms": 1798387000003})
        negatives.append(("extra-normal-tab", s, "clean log\n", "136.0.7103.60", "expected exactly 2 normal tabs"))
        s = make_valid_state(); s["active_tab_id"] = "tab-1"
        negatives.append(("active-tab-mismatch", s, "clean log\n", "136.0.7103.60", "active_tab_id mismatch"))
        negatives.append(("json-root-null", None, "clean log\n", "136.0.7103.60", "root must be a JSON object"))
        s = make_valid_state(); s["tabs"][0]["id"] = "   "
        negatives.append(("empty-tab-id", s, "clean log\n", "136.0.7103.60", "missing or empty id"))
        s = make_valid_state(); del s["tabs"][0]["id"]
        negatives.append(("missing-tab-id", s, "clean log\n", "136.0.7103.60", "missing or empty id"))
        s = make_valid_state(); s["tabs"][1]["id"] = "tab-1"
        negatives.append(("duplicate-tab-id", s, "clean log\n", "136.0.7103.60", "duplicate tab id"))
        s = make_valid_state(); s["tabs"][0]["url"] = "https://evil.example/page-a"
        negatives.append(("wrong-origin-same-path", s, "clean log\n", "136.0.7103.60", "exact URL"))
        s = make_valid_state(); s["tabs"][0]["url"] = "http://10.0.2.2:18080/page-a-other"
        negatives.append(("path-suffix-spoof", s, "clean log\n", "136.0.7103.60", "exact URL"))

        # 6h. v1 MobileSpaceStore negative cases: incognito leaks, missing/bad tab_snapshot, version/spaces corruption
        s = make_valid_v1_state()
        s["spaces"].append({"id": "space-incognito", "title": "Incognito", "icon_key": "eye_off", "kind": "regular"})
        negatives.append(("v1-space-incognito-id", s, "clean log\n", "136.0.7103.60", "leaked incognito space"))
        s = make_valid_v1_state()
        s["spaces"].append({"id": "space-secret", "title": "Secret", "icon_key": "eye_off", "kind": "incognito"})
        negatives.append(("v1-space-incognito-kind", s, "clean log\n", "136.0.7103.60", "kind='incognito'"))
        s = make_valid_v1_state()
        s["spaces"][0]["is_incognito"] = True
        negatives.append(("v1-space-is-incognito-flag", s, "clean log\n", "136.0.7103.60", "is_incognito=true"))
        s = make_valid_v1_state()
        s["active_space_id"] = "space-incognito"
        negatives.append(("v1-active-space-incognito", s, "clean log\n", "136.0.7103.60", "leaked incognito active_space_id"))
        s = make_valid_v1_state()
        s["tab_snapshot"]["tabs"].append(
            {"id": "incog-1", "url": "http://10.0.2.2:18080/private-page", "title": "Private", "last_active_ms": 1798387000003}
        )
        negatives.append(("v1-tab-snapshot-incog-id", s, "clean log\n", "136.0.7103.60", "leaked incognito tab"))
        s = make_valid_v1_state()
        s["tab_snapshot"]["active_tab_id"] = "incog-9"
        negatives.append(("v1-tab-snapshot-incog-active", s, "clean log\n", "136.0.7103.60", "leaked incognito tab_snapshot.active_tab_id"))
        s = make_valid_v1_state()
        s["spaces"][0]["pinned_sites"].append({"url": "http://10.0.2.2:18080/incognito", "title": "Leak"})
        negatives.append(("v1-forbidden-substring", s, "clean log\n", "136.0.7103.60", "leaked forbidden substring"))
        s = make_valid_v1_state()
        del s["tab_snapshot"]["tabs"]
        negatives.append(("v1-tab-snapshot-missing-tabs", s, "clean log\n", "136.0.7103.60", "'tab_snapshot.tabs' must be a list"))
        s = make_valid_v1_state()
        s["tab_snapshot"] = []
        negatives.append(("v1-tab-snapshot-not-object", s, "clean log\n", "136.0.7103.60", "'tab_snapshot' must be a JSON object"))
        s = make_valid_v1_state()
        s["version"] = 2
        negatives.append(("v1-bad-version", s, "clean log\n", "136.0.7103.60", "'version' must be integer 1"))
        s = make_valid_v1_state()
        s["version"] = 1.0
        negatives.append(("v1-float-version", s, "clean log\n", "136.0.7103.60", "'version' must be integer 1"))
        s = make_valid_v1_state()
        s["version"] = True
        negatives.append(("v1-bool-version", s, "clean log\n", "136.0.7103.60", "'version' must be integer 1"))
        s = make_valid_v1_state()
        s["spaces"] = []
        negatives.append(("v1-empty-spaces", s, "clean log\n", "136.0.7103.60", "'spaces' must be a non-empty list"))
        s = make_valid_v1_state()
        s["active_space_id"] = "space-nonexistent"
        negatives.append(("v1-missing-active-space", s, "clean log\n", "136.0.7103.60", "not found in spaces"))
        s = make_valid_v1_state()
        del s["active_space_id"]
        negatives.append(("v1-absent-active-space", s, "clean log\n", "136.0.7103.60", "'active_space_id' must be a non-empty string"))
        s = make_valid_v1_state()
        s["tabs"] = [{"id": "incog-hidden", "url": "http://10.0.2.2:18080/hidden", "title": "Hidden"}]
        negatives.append(("v1-mixed-top-tabs", s, "clean log\n", "136.0.7103.60", "must not contain legacy top-level 'tabs'"))
        s = make_valid_v1_state()
        s["archived_tabs"] = []
        negatives.append(("v1-mixed-top-archived", s, "clean log\n", "136.0.7103.60", "must not contain legacy top-level 'archived_tabs'"))
        s = make_valid_v1_state()
        s["active_tab_id"] = "tab-2"
        negatives.append(("v1-mixed-top-active-tab", s, "clean log\n", "136.0.7103.60", "must not contain legacy top-level 'active_tab_id'"))
        s = make_valid_state()
        s["spaces"] = [{"id": "space-work", "title": "Work", "kind": "regular"}]
        negatives.append(("legacy-mixed-spaces", s, "clean log\n", "136.0.7103.60", "must not contain legacy top-level 'tabs'"))
        s = make_valid_state()
        s["version"] = 2
        negatives.append(("legacy-mixed-version", s, "clean log\n", "136.0.7103.60", "'version' must be integer 1"))
        s = make_valid_v1_state()
        s["incognito_tabs"] = {"secret": 1}
        negatives.append(("v1-top-incog-object", s, "clean log\n", "136.0.7103.60", "'incognito_tabs' must be an empty list"))
        s = make_valid_v1_state()
        s["incognito_tabs"] = None
        negatives.append(("v1-top-incog-null", s, "clean log\n", "136.0.7103.60", "'incognito_tabs' must be an empty list"))
        s = make_valid_v1_state()
        s["tab_snapshot"]["incognito_tabs"] = {"secret": 1}
        negatives.append(("v1-nested-incog-object", s, "clean log\n", "136.0.7103.60", "'tab_snapshot.incognito_tabs' must be an empty list"))
        s = make_valid_v1_state()
        s["tab_snapshot"]["incognito_tabs"] = None
        negatives.append(("v1-nested-incog-null", s, "clean log\n", "136.0.7103.60", "'tab_snapshot.incognito_tabs' must be an empty list"))
        s = make_valid_state()
        s["incognito_tabs"] = {"secret": 1}
        negatives.append(("legacy-top-incog-object", s, "clean log\n", "136.0.7103.60", "'incognito_tabs' must be an empty list"))
        s = make_valid_state()
        s["incognito_tabs"] = None
        negatives.append(("legacy-top-incog-null", s, "clean log\n", "136.0.7103.60", "'incognito_tabs' must be an empty list"))
        s = make_valid_v1_state()
        s["tab_snapshot"]["settings"] = []
        negatives.append(("v1-bad-settings", s, "clean log\n", "136.0.7103.60", "'tab_snapshot.settings' must be a JSON object"))
        s = make_valid_v1_state()
        s["tab_snapshot"]["settings"] = None
        negatives.append(("v1-null-settings", s, "clean log\n", "136.0.7103.60", "'tab_snapshot.settings' must be a JSON object"))
        s = make_valid_state()
        s["settings"] = []
        negatives.append(("legacy-bad-settings", s, "clean log\n", "136.0.7103.60", "'settings' must be a JSON object"))
        s = make_valid_state()
        s["settings"] = None
        negatives.append(("legacy-null-settings", s, "clean log\n", "136.0.7103.60", "'settings' must be a JSON object"))
        negatives.append(("unrecognized-empty-object", {}, "clean log\n", "136.0.7103.60", "either v1 'tab_snapshot' object or legacy"))

        for name, st, lg, wv, needle in negatives:
            write_case(st, lg)
            errs = verify_artifacts(state_p, log_p, expected, forbidden, "android", webview_version=wv)
            if not errs:
                raise SystemExit(f"ERROR: negative test '{name}' unexpectedly passed!")
            joined = " | ".join(errs)
            if needle not in joined:
                raise SystemExit(
                    f"ERROR: negative test '{name}' failed with unexpected reason: {joined!r} (expected {needle!r})"
                )
            print(f"[self-test] PASS negative ({name}): rejected -> {errs[0]}")

        # 6i. JSON-escaped forbidden substring tests (e.g. "zan-\u0069ncognito") for both v1 and legacy
        for fmt_name, base_obj in (("v1-escaped-forbidden", make_valid_v1_state()), ("legacy-escaped-forbidden", make_valid_state())):
            raw_escaped = json.dumps(base_obj)[:-1] + ', "note": "zan-\\u0069ncognito"}'
            with open(state_p, "w", encoding="utf-8") as f:
                f.write(raw_escaped)
            with open(log_p, "w", encoding="utf-8") as f:
                f.write("clean log\n")
            errs = verify_artifacts(state_p, log_p, expected, forbidden, "android", webview_version="136.0.7103.60")
            assert errs and "leaked forbidden substring 'zan-incognito'" in " | ".join(errs), (
                f"{fmt_name} failed to catch escaped forbidden substring: {errs}"
            )
            print(f"[self-test] PASS negative ({fmt_name}): rejected -> {errs[0]}")

        # 7. Server request-log checks: relaunch reload + incognito visit + HTTP 500 + wrong path
        req_log_p = os.path.join(td, "smoke-server.log")
        with open(req_log_p, "w", encoding="utf-8") as f:
            f.write('127.0.0.1 - "GET /page-a HTTP/1.1" 200 -\n')
            f.write('127.0.0.1 - "GET /page-b HTTP/1.1" 200 -\n')

        ok_neg, msg_neg, _ = check_request_log(req_log_p, 2, "/page-b")
        assert not ok_neg, "relaunch reload negative (0 new lines) unexpectedly passed"
        print(f"[self-test] PASS negative (relaunch-no-reload): rejected -> {msg_neg}")

        ok_inc_neg, msg_inc_neg, _ = check_request_log(req_log_p, 2, "/incognito")
        assert not ok_inc_neg, "incognito-not-visited negative unexpectedly passed"
        print(f"[self-test] PASS negative (incognito-not-visited): rejected -> {msg_inc_neg}")

        with open(req_log_p, "a", encoding="utf-8") as f:
            f.write('127.0.0.1 - "GET /page-b HTTP/1.1" 500 -\n')
            f.write('127.0.0.1 - "GET /page-b-other HTTP/1.1" 200 -\n')
        ok_500, msg_500, _ = check_request_log(req_log_p, 2, "/page-b")
        assert not ok_500, "HTTP 500 / wrong-path negative unexpectedly passed"
        print(f"[self-test] PASS negative (relaunch-500-or-wrong-path): rejected -> {msg_500}")

        with open(req_log_p, "a", encoding="utf-8") as f:
            f.write('127.0.0.1 - "GET /incognito HTTP/1.1" 200 -\n')
            f.write('127.0.0.1 - "GET /page-b HTTP/1.1" 200 -\n')
        ok_inc_pos, msg_inc_pos, _ = check_request_log(req_log_p, 4, "/incognito")
        assert ok_inc_pos, f"incognito positive failed: {msg_inc_pos}"
        print(f"[self-test] PASS positive (incognito-visited): {msg_inc_pos}")
        ok_pos, msg_pos, _ = check_request_log(req_log_p, 4, "/page-b")
        assert ok_pos, f"relaunch reload positive failed: {msg_pos}"
        print(f"[self-test] PASS positive (relaunch-reload): {msg_pos}")

        # Only fresh successful requests within the deadline count, even on a late read.
        for stamp, status, path, accepted in (
            (12.5, 200, "/page-b", True),
            (13, 200, "/page-b", True),
            (13.001, 200, "/page-b", False),
            (12, 500, "/page-b", False),
            (12, 200, "/page-a", False),
        ):
            with open(req_log_p, "w", encoding="utf-8") as f:
                f.write('[mono=11] "GET /page-b HTTP/1.1" 200 -\n')
                f.write(f'[mono={stamp}] "GET {path} HTTP/1.1" {status} -\n')
            ok, msg, hit = check_request_log(req_log_p, 1, "/page-b", max_mono=13, read_mono=14)
            assert ok == accepted and hit == (stamp if accepted else None), msg
            if stamp == 12.5:
                rc, out, err = run_wait_request_cli([req_log_p, "1", "/page-b", "--start-mono", "10", "--timeout", "13"])
                assert rc == 0 and out.startswith("PASS: relaunch_first_200_ms=2500 "), (out, err)
        rc, _, err = run_wait_request_cli([req_log_p, "1", "/page-b", "--timeout", "0"])
        assert rc != 0 and "/page-a" in err, err

    print("[self-test] ALL ASSERTION ENGINE SELF-TESTS PASSED")


INSETS_TYPE_IME_RE = re.compile(r"\b(?:mType|type)\s*=\s*(?:ime|ITYPE_IME)\b", re.IGNORECASE)
FRAME_RECT_RE = re.compile(
    r"\b(?:mFrame|frame|mShownFrame)\s*=\s*\[\s*(-?\d+(?:\.\d+)?)\s*,\s*(-?\d+(?:\.\d+)?)\s*\]\s*\[\s*(-?\d+(?:\.\d+)?)\s*,\s*(-?\d+(?:\.\d+)?)\s*\]"
)
CONTENT_INSETS_RE = re.compile(
    r"\bmGivenContentInsets\s*=\s*\[\s*(-?\d+(?:\.\d+)?)\s*,\s*(-?\d+(?:\.\d+)?)\s*\]\s*\[\s*(-?\d+(?:\.\d+)?)\s*,\s*(-?\d+(?:\.\d+)?)\s*\]"
)
VISIBLE_FLAG_RE = re.compile(r"\b(?:mVisible|visible)\s*=\s*(true|false)\b", re.IGNORECASE)
DISPLAY_HEADER_RE = re.compile(r"^\s*Display(?::\s+mDisplayId=|\s+#?)(\d+)\b")
DISPLAY_ID_FIELD_RE = re.compile(r"\b(?:mDisplayId\s*=\s*|displayId(?:\s*=\s*|\s+))(\d+)\b")
WINDOW_HEADER_RE = re.compile(r"^\s*Window\s*(?:#\d+\s+)?Window\{([^\n}]*)\}")
INSETS_TYPE_STATUS_RE = re.compile(
    r"\b(?:mType|type)\s*=\s*(?:statusBars|ITYPE_STATUS_BAR|displayCutoutTop|displayCutout|ITYPE_TOP_DISPLAY_CUTOUT)\b"
)
INSETS_TYPE_CUTOUT_RE = re.compile(
    r"\b(?:mType|type)\s*=\s*(?:displayCutoutTop|displayCutout|ITYPE_TOP_DISPLAY_CUTOUT)\b"
)
DISPLAY_CUTOUT_INSETS_RE = re.compile(
    r"\bDisplayCutout\{[^}\n]*\binsets\s*=\s*Rect\(\s*(-?\d+)\s*,\s*(-?\d+)\s*(?:-|,)\s*(-?\d+)\s*,\s*(-?\d+)\s*\)[^}\n]*\}"
)
SIDE_HINT_RE = re.compile(r"\bsideHint\s*=\s*([A-Za-z_]+)\b", re.IGNORECASE)
DISPLAY_DEVICE_INACTIVE_RE = re.compile(r"\bstate\s+(?:OFF|DOZE(?:_SUSPEND)?)\b")
UNIQUE_ID_KEY_RE = re.compile(r"\b(?:mUniqueId|uniqueId)(?:\s*=\s*|\s+)")
UNIQUE_ID_VALUE_RE = re.compile(
    r'''(?:"([^"\r\n]*)"|'([^'\r\n]*)'|([^\s'",}\)]+))(?=$|[\s,}\)])'''
)
UNIQUE_ID_BAD_CHARS_RE = re.compile(r"""[\s,'"]""")


def _parse_unique_id_tokens(line):
    if "uniqueId" not in line and "mUniqueId" not in line:
        return [], False
    uids = []
    malformed = False
    for km in UNIQUE_ID_KEY_RE.finditer(line):
        vm = UNIQUE_ID_VALUE_RE.match(line, km.end())
        if vm is None:
            malformed = True
            continue
        raw = vm.group(1) if vm.group(1) is not None else (vm.group(2) if vm.group(2) is not None else vm.group(3))
        if raw == "" or raw.lower() == "null":
            continue
        if UNIQUE_ID_BAD_CHARS_RE.search(raw):
            malformed = True
            continue
        uids.append(raw)
    return uids, malformed


def _extract_unique_id(line):
    uids, malformed = _parse_unique_id_tokens(line)
    if malformed:
        return None, True
    if not uids:
        return None, False
    if len(set(uids)) > 1:
        return None, True
    return uids[0], False
CUTOUT_NULL_RE = re.compile(
    r"\b(?:mBaseDisplayCutout|mDisplayCutout|DisplayCutout|cutout)\s*(?:=\s*|\s+)(?:WmDisplayCutout\{\s*(?:null|NO_CUTOUT)\s*\}|null|NO_CUTOUT)\b"
)
WINDOW_FOCUS_RE = re.compile(r"\bmCurrentFocus\s*=\s*(null|Window\{[^\n}]*\})")
WINDOW_FLAGS_CLAUSE_RE = re.compile(r"(?<![A-Za-z0-9_])(?:fl|flags)\s*=\s*([^\n}]+)")
WINDOW_FLAGS_HEX_RE = re.compile(r"^(?:0[xX]|#)([0-9a-fA-F]+)\b")
WINDOW_FLAGS_SECURE_SYM_RE = re.compile(r"\b(?:FLAG_)?SECURE\b")
INPUT_SHOWN_RE = re.compile(r"\bmInputShown\s*=\s*(true|false)\b", re.IGNORECASE)


def _parse_display_header(line):
    if line.startswith("WINDOW MANAGER "):
        return "reset", None
    dm = DISPLAY_HEADER_RE.match(line)
    if dm:
        return "display", int(dm.group(1))
    return None, None


def _valid_ime_top(left, top, right, bottom, screen_w, screen_h):
    if screen_h <= 0:
        return None
    if bottom <= top:
        return None
    if bottom < screen_h * 0.85 or bottom > screen_h * 1.05:
        return None
    if screen_w is not None and screen_w > 0:
        frame_w = right - left
        if frame_w <= 0:
            return None
        if frame_w < screen_w * 0.50 or frame_w > screen_w * 1.05:
            return None
        if left < -screen_w * 0.05 or right > screen_w * 1.05:
            return None
    min_ratio = 0.25 if (screen_w is not None and screen_w > screen_h) else 0.35
    min_top = screen_h * min_ratio
    max_top = screen_h * 0.90
    if top < min_top or top >= max_top:
        return None
    return int(round(top))


def parse_android_ime_top(window_dump, screen_w, screen_h, input_method_dump=""):
    if screen_h <= 0 or not window_dump:
        return None

    insets_candidates = []
    saw_insets_ime = False
    saw_insets_visible = False
    current_display_id = None

    for line in window_dump.splitlines():
        hdr_kind, hdr_id = _parse_display_header(line)
        if hdr_kind == "reset":
            current_display_id = None
            continue
        if hdr_kind == "display":
            current_display_id = hdr_id
            continue
        if current_display_id is not None and current_display_id != 0:
            continue
        if "InsetsSource" not in line:
            continue
        for seg in line.split("InsetsSource")[1:]:
            if not INSETS_TYPE_IME_RE.search(seg):
                continue
            vm = VISIBLE_FLAG_RE.search(seg)
            if not vm:
                continue
            saw_insets_ime = True
            if vm.group(1).lower() != "true":
                continue
            saw_insets_visible = True
            fm = FRAME_RECT_RE.search(seg)
            if not fm:
                continue
            left = float(fm.group(1))
            top = float(fm.group(2))
            right = float(fm.group(3))
            bottom = float(fm.group(4))
            cand = _valid_ime_top(left, top, right, bottom, screen_w, screen_h)
            if cand is not None:
                insets_candidates.append(cand)

    if insets_candidates:
        return min(insets_candidates)
    if saw_insets_ime and not saw_insets_visible:
        return None

    im_shown = None
    if input_method_dump:
        im_matches = INPUT_SHOWN_RE.findall(input_method_dump)
        if im_matches:
            im_shown = im_matches[-1].lower() == "true"

    if im_shown is False:
        return None

    window_candidates = []
    in_im_block = False
    im_block_lines = []
    block_display_id = None
    current_display_id = None

    def _flush_im_block(lines, disp_id):
        if not lines:
            return
        if disp_id is not None and disp_id != 0:
            return
        text = "\n".join(lines)
        dfm = DISPLAY_ID_FIELD_RE.search(text)
        if dfm and int(dfm.group(1)) != 0:
            return
        has_neg = bool(
            re.search(
                r"\b(?:isOnScreen|isVisible|visible|mHasSurface)\s*=\s*false\b|\bmViewVisibility\s*=\s*0x(?:4|8)\b",
                text,
                re.IGNORECASE,
            )
        )
        if has_neg:
            return
        has_pos = bool(
            re.search(r"\b(?:isOnScreen|isVisible|visible)\s*=\s*true\b", text, re.IGNORECASE)
        ) or (
            bool(re.search(r"\bmHasSurface\s*=\s*true\b", text, re.IGNORECASE))
            and bool(re.search(r"\bmViewVisibility\s*=\s*0x0\b", text, re.IGNORECASE))
        )
        if not has_pos:
            if im_shown is True:
                has_pos = True
            else:
                return
        for fm in FRAME_RECT_RE.finditer(text):
            left = float(fm.group(1))
            top = float(fm.group(2))
            right = float(fm.group(3))
            bottom = float(fm.group(4))
            cand = _valid_ime_top(left, top, right, bottom, screen_w, screen_h)
            if cand is not None:
                window_candidates.append(cand)
            elif top == 0.0 and bottom > 0.0:
                cm = CONTENT_INSETS_RE.search(text)
                if cm:
                    inset_top = float(cm.group(2))
                    cand2 = _valid_ime_top(left, inset_top, right, bottom, screen_w, screen_h)
                    if cand2 is not None:
                        window_candidates.append(cand2)

    for line in window_dump.splitlines():
        hdr_kind, hdr_id = _parse_display_header(line)
        if hdr_kind is not None:
            if in_im_block:
                _flush_im_block(im_block_lines, block_display_id)
                im_block_lines = []
                in_im_block = False
            current_display_id = hdr_id if hdr_kind == "display" else None
            continue
        hm = WINDOW_HEADER_RE.match(line)
        if hm:
            if in_im_block:
                _flush_im_block(im_block_lines, block_display_id)
                im_block_lines = []
            in_im_block = bool(re.search(r"\bInputMethod\b", hm.group(1)))
            block_display_id = current_display_id
            if in_im_block:
                im_block_lines.append(line)
            continue
        if in_im_block:
            if line and not line[0].isspace():
                _flush_im_block(im_block_lines, block_display_id)
                im_block_lines = []
                in_im_block = False
            else:
                im_block_lines.append(line)
    if in_im_block:
        _flush_im_block(im_block_lines, block_display_id)

    if window_candidates:
        return min(window_candidates)
    return None


def android_search_dpi(screen_w, screen_h, density=None):
    # The display's own density, or a 411pt-wide phone's where none is known.
    short = min(int(screen_w), int(screen_h)) if screen_w is not None else int(screen_h)
    return int(density) if density else (short * 160) // 411


def _clean_excerpt(text, limit=180):
    s = re.sub(r"\s+", " ", (text or "").strip())
    if len(s) > limit:
        return s[: limit - 3] + "..."
    return s


def inspect_android_status_bar_foot(window_dump, screen_h, dpi, display_dump=None, screen_w=None):
    # Safe top inset on the primary display (displayId=0):
    # 1) Primary source: dumpsys window display 0 statusBars + explicit DisplayCutout / TOP displayCutout* InsetsSource.
    #    When display 0 already reports an explicit valid non-zero cutout in window_dump, never let dumpsys display override it.
    # 2) Fallback: active primary DisplayDeviceInfo lines (excluding EXTERNAL, state OFF/DOZE, and any UID mapped to displayId != 0;
    #    matching display 0's uniqueId when known, else unambiguous FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY / single active INTERNAL).
    max_top = int(screen_h) * 0.15
    max_cutout_bound = int(screen_h) / 3.0
    status_candidates = []
    win_cutout_candidates = []
    win_cutout_errors = []
    embedded_device_lines = []
    display_uids = {}
    uid_errors = []

    def _record_display_uid(disp_id, line):
        if disp_id is None or "DisplayDeviceInfo{" in line:
            return
        uids, malformed = _parse_unique_id_tokens(line)
        if malformed:
            uid_errors.append(_clean_excerpt(line, limit=120))
        for uid in uids:
            display_uids.setdefault(disp_id, set()).add(uid)

    def _inspect_cutout_tokens(line, out_candidates, out_errors):
        has_cutout_obj = "DisplayCutout{" in line
        has_cutout_kw = bool(re.search(r"\b(?:mDisplayCutout|DisplayCutout|cutout)\b", line))
        if not has_cutout_obj and not has_cutout_kw:
            return
        if not has_cutout_obj:
            if CUTOUT_NULL_RE.search(line):
                return
            out_errors.append(_clean_excerpt(line, limit=120))
            return
        matches = list(DISPLAY_CUTOUT_INSETS_RE.finditer(line))
        if not matches:
            out_errors.append(_clean_excerpt(line, limit=120))
            return
        for cm in matches:
            top_inset = int(cm.group(2))
            if top_inset < 0 or top_inset >= max_cutout_bound:
                out_errors.append(f"out-of-range cutout top={top_inset} (screen_h={screen_h})")
            elif top_inset > 0:
                out_candidates.append((top_inset, _clean_excerpt(line)))

    def _scan_window_line(line, cur_disp):
        if "DisplayDeviceInfo{" in line:
            embedded_device_lines.append(line)
            return
        _record_display_uid(cur_disp, line)
        if "InsetsSource" in line:
            for seg in line.split("InsetsSource")[1:]:
                if not INSETS_TYPE_STATUS_RE.search(seg):
                    continue
                vm = VISIBLE_FLAG_RE.search(seg)
                if vm and vm.group(1).lower() == "false":
                    continue
                if INSETS_TYPE_CUTOUT_RE.search(seg):
                    sh_m = SIDE_HINT_RE.search(seg)
                    side_hint = sh_m.group(1).upper() if sh_m else None
                    if side_hint in ("LEFT", "RIGHT", "BOTTOM"):
                        continue
                    is_explicit_top = (side_hint == "TOP") or bool(
                        re.search(r"\b(?:mType|type)\s*=\s*(?:displayCutoutTop|ITYPE_TOP_DISPLAY_CUTOUT)\b", seg)
                    )
                    fm = FRAME_RECT_RE.search(seg)
                    if not fm:
                        if is_explicit_top or "frame=" in seg or "mFrame=" in seg:
                            win_cutout_errors.append(
                                f"unparseable TOP displayCutout InsetsSource: {_clean_excerpt('InsetsSource' + seg, limit=120)}"
                            )
                        continue
                    left = float(fm.group(1))
                    top = float(fm.group(2))
                    right = float(fm.group(3))
                    bottom = float(fm.group(4))
                    if not is_explicit_top:
                        if not (top == 0 and left == 0 and (screen_w is None or right >= float(screen_w) / 2.0)):
                            continue
                    val = int(bottom)
                    if top != 0 or val < 0 or val >= max_cutout_bound:
                        win_cutout_errors.append(f"out-of-range TOP displayCutout InsetsSource top={val}")
                    elif val > 0:
                        win_cutout_candidates.append((val, _clean_excerpt("InsetsSource" + seg)))
                else:
                    fm = FRAME_RECT_RE.search(seg)
                    if fm and float(fm.group(2)) == 0:
                        val = int(float(fm.group(4)))
                        if 0 < val <= max_top:
                            status_candidates.append((val, _clean_excerpt("InsetsSource" + seg)))
        _inspect_cutout_tokens(line, win_cutout_candidates, win_cutout_errors)

    section_display_id = None
    display_id = None
    in_window = False
    window_lines = []
    window_section_disp = None

    def _flush_window():
        nonlocal in_window, window_lines, window_section_disp
        if not in_window:
            return
        text = "\n".join(window_lines)
        dfm = DISPLAY_ID_FIELD_RE.search(text)
        disp = int(dfm.group(1)) if dfm else window_section_disp
        if disp in (None, 0):
            for wl in window_lines:
                _scan_window_line(wl, disp)
        else:
            for wl in window_lines:
                _record_display_uid(disp, wl)
        in_window = False
        window_lines = []
        window_section_disp = None

    for line in (window_dump or "").splitlines():
        hdr_kind, hdr_id = _parse_display_header(line)
        if hdr_kind is not None:
            _flush_window()
            section_display_id = hdr_id if hdr_kind == "display" else None
            display_id = section_display_id
            _record_display_uid(display_id, line)
            continue
        if WINDOW_HEADER_RE.match(line):
            _flush_window()
            in_window = True
            window_section_disp = section_display_id
            window_lines = [line]
            continue
        if in_window:
            if line and not line[0].isspace():
                _flush_window()
            else:
                window_lines.append(line)
                continue
        dfm = DISPLAY_ID_FIELD_RE.search(line)
        if dfm:
            display_id = int(dfm.group(1))
        if display_id not in (None, 0):
            _record_display_uid(display_id, line)
            continue
        _scan_window_line(line, display_id)

    _flush_window()
    if win_cutout_errors:
        fallback_top = max(status_candidates, key=lambda item: item[0])[0] if status_candidates else (24 * dpi) // 160
        return {
            "safe_top": fallback_top,
            "source": "none",
            "trusted": False,
            "has_win_cutout": False,
            "excerpt": f"invalid primary window cutout: {win_cutout_errors[0]}",
        }

    device_lines = list(embedded_device_lines)
    if display_dump:
        disp_section_id = None
        for line in display_dump.splitlines():
            hdr_kind, hdr_id = _parse_display_header(line)
            if hdr_kind is not None:
                disp_section_id = hdr_id if hdr_kind == "display" else None
                _record_display_uid(disp_section_id, line)
                continue
            dfm = DISPLAY_ID_FIELD_RE.search(line)
            if dfm:
                disp_section_id = int(dfm.group(1))
            if "DisplayDeviceInfo{" in line:
                device_lines.append(line)
            else:
                _record_display_uid(disp_section_id, line)

    primary_uids = display_uids.get(0, set())
    non_primary_uids = set().union(*(uids for did, uids in display_uids.items() if did != 0)) if display_uids else set()

    eligible = []
    seen_eligible = set()
    ignored_external = 0
    for line in device_lines:
        if "type EXTERNAL" in line:
            ignored_external += 1
            continue
        if "type VIRTUAL" in line or DISPLAY_DEVICE_INACTIVE_RE.search(line):
            continue
        if "FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY" in line or "type INTERNAL" in line:
            line_uid, line_uid_malformed = _extract_unique_id(line)
            if line_uid_malformed:
                uid_errors.append(_clean_excerpt(line, limit=120))
                continue
            if line_uid is not None and line_uid in non_primary_uids:
                continue
            norm = _clean_excerpt(line, limit=1000)
            if norm not in seen_eligible:
                seen_eligible.add(norm)
                eligible.append(line)

    if uid_errors:
        fallback_top = max(status_candidates, key=lambda item: item[0])[0] if status_candidates else (24 * dpi) // 160
        return {
            "safe_top": fallback_top,
            "source": "none",
            "trusted": False,
            "has_win_cutout": False,
            "excerpt": f"malformed display uniqueId: {uid_errors[0]}",
        }
    if len(primary_uids) > 1 or bool(primary_uids & non_primary_uids):
        fallback_top = max(status_candidates, key=lambda item: item[0])[0] if status_candidates else (24 * dpi) // 160
        return {
            "safe_top": fallback_top,
            "source": "none",
            "trusted": False,
            "has_win_cutout": False,
            "excerpt": f"conflicting primary display uniqueIds: primary={sorted(primary_uids)!r}, non_primary={sorted(non_primary_uids)!r}",
        }
    if win_cutout_candidates:
        best_val, best_ex = max(status_candidates + win_cutout_candidates, key=lambda item: item[0])
        return {
            "safe_top": best_val,
            "source": "window",
            "trusted": True,
            "has_win_cutout": True,
            "excerpt": best_ex,
        }

    uid_conflict = False
    uid_mismatch = False
    uid_ambiguous = False
    display0_unique_id = None
    if len(primary_uids) > 1:
        uid_conflict = True
        selected = []
    elif len(primary_uids) == 1:
        display0_unique_id = next(iter(primary_uids))
        if display0_unique_id in non_primary_uids:
            uid_conflict = True
            selected = []
        else:
            selected = [l for l in eligible if _extract_unique_id(l)[0] == display0_unique_id]
            if not selected:
                uid_mismatch = True
    else:
        default_flagged = [l for l in eligible if "FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY" in l]
        selected = default_flagged if default_flagged else eligible
        if len(selected) > 1:
            line_uids = [_extract_unique_id(l)[0] for l in selected]
            if any(uid is None for uid in line_uids) or len(set(line_uids)) > 1:
                uid_ambiguous = True
                selected = []

    disp_cutout_candidates = []
    disp_cutout_errors = []
    for line in selected:
        _inspect_cutout_tokens(line, disp_cutout_candidates, disp_cutout_errors)

    best_status = max(status_candidates, key=lambda item: item[0]) if status_candidates else None
    best_disp = max(disp_cutout_candidates, key=lambda item: item[0]) if disp_cutout_candidates else None
    if selected and not disp_cutout_errors:
        if best_disp is not None and (best_status is None or best_disp[0] > best_status[0]):
            return {
                "safe_top": best_disp[0],
                "source": "display",
                "trusted": True,
                "has_win_cutout": False,
                "excerpt": best_disp[1],
            }
        if best_status is not None:
            return {
                "safe_top": best_status[0],
                "source": "window",
                "trusted": True,
                "has_win_cutout": False,
                "excerpt": best_status[1],
            }

    fallback_top = best_status[0] if best_status is not None else (24 * dpi) // 160
    if disp_cutout_errors:
        reason = f"invalid primary display cutout: {disp_cutout_errors[0]}"
    elif uid_conflict:
        reason = f"conflicting primary display uniqueIds: {sorted(primary_uids)!r}"
    elif uid_mismatch:
        reason = f"primary display uniqueId={display0_unique_id!r} not found in active INTERNAL display info"
    elif uid_ambiguous:
        reason = "ambiguous primary INTERNAL display uniqueId in dumpsys display"
    elif not (window_dump or "").strip() and not (display_dump or "").strip():
        reason = "empty window/display dumps"
    elif not selected and best_status is not None:
        if ignored_external > 0:
            reason = f"primary INTERNAL display unconfirmed in dumpsys display (ignored_external={ignored_external})"
        else:
            reason = "primary INTERNAL display unconfirmed in dumpsys display"
    elif ignored_external > 0:
        reason = f"no primary statusBars/displayCutout (ignored_external={ignored_external})"
    else:
        reason = "no primary statusBars/displayCutout"
    return {
        "safe_top": fallback_top,
        "source": "none",
        "trusted": False,
        "has_win_cutout": False,
        "excerpt": reason,
    }


def android_status_bar_foot(window_dump, screen_h, dpi, display_dump=None, screen_w=None):
    return inspect_android_status_bar_foot(window_dump, screen_h, dpi, display_dump=display_dump, screen_w=screen_w)["safe_top"]


def android_search_head_foot(window_dump, screen_h, dpi):
    # Where the search's own head ends: the status bar, 8pt, and a 44pt bar.
    return android_status_bar_foot(window_dump, screen_h, dpi) + (52 * dpi) // 160


def spaces_row_y(safe_top, dpi=160):
    # The Spaces' row of pills stands 1pt under the screen's safe head and is 44pt tall: its middle, where a tap on a
    # pill and a swipe along the row both go.
    return int(safe_top) + (23 * int(dpi)) // 160


def inspect_android_spaces_row_y(window_dump, screen_w, screen_h, density=None, display_dump=None):
    dpi = android_search_dpi(screen_w, screen_h, density)
    info = inspect_android_status_bar_foot(window_dump, screen_h, dpi, display_dump=display_dump, screen_w=screen_w)
    info["dpi"] = dpi
    info["y"] = spaces_row_y(info["safe_top"], dpi)
    return info


def compute_android_spaces_row_y(window_dump, screen_w, screen_h, density=None, display_dump=None):
    return inspect_android_spaces_row_y(window_dump, screen_w, screen_h, density=density, display_dump=display_dump)["y"]


def _paeth_predictor(a, b, c):
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _decode_png_rgb_rows(path, max_row=None):
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 33 or data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"invalid PNG signature in {path}")
    pos = 8
    width = height = bit_depth = color_type = interlace = None
    idat_parts = []
    saw_iend = False
    saw_trns = False
    while pos + 8 <= len(data):
        length, ctype = struct.unpack(">I4s", data[pos : pos + 8])
        pos += 8
        if pos + length + 4 > len(data):
            raise ValueError(f"truncated PNG chunk {ctype!r} in {path}")
        chunk = data[pos : pos + length]
        crc_stored = struct.unpack(">I", data[pos + length : pos + length + 4])[0]
        crc_calc = zlib.crc32(ctype + chunk) & 0xFFFFFFFF
        if crc_calc != crc_stored:
            raise ValueError(f"PNG CRC mismatch in chunk {ctype!r} of {path}")
        pos += length + 4
        if ctype == b"IHDR":
            if length != 13:
                raise ValueError(f"invalid IHDR length {length} in {path}")
            width, height, bit_depth, color_type, _comp, _filt, interlace = struct.unpack(">IIBBBBB", chunk)
        elif ctype == b"tRNS":
            saw_trns = True
        elif ctype == b"IDAT":
            idat_parts.append(chunk)
        elif ctype == b"IEND":
            if length != 0:
                raise ValueError(f"invalid IEND length {length} in {path}")
            saw_iend = True
            break
    if not saw_iend:
        raise ValueError(f"truncated PNG missing IEND chunk in {path}")
    if width is None or height is None or width <= 0 or height <= 0:
        raise ValueError(f"missing or empty IHDR in {path}")
    if bit_depth != 8 or color_type not in (2, 6) or interlace != 0:
        raise ValueError(f"unsupported PNG format in {path}: bit_depth={bit_depth}, color_type={color_type}, interlace={interlace}")
    if color_type == 2 and saw_trns:
        raise ValueError(f"unsupported RGB PNG with tRNS transparency chunk in {path}")
    bpp = 3 if color_type == 2 else 4
    stride = width * bpp
    raw = zlib.decompress(b"".join(idat_parts))
    expected_raw_len = height * (stride + 1)
    if len(raw) != expected_raw_len:
        raise ValueError(f"unexpected PNG decompressed byte length {len(raw)} != {expected_raw_len} in {path}")
    need_rows = height if max_row is None else min(height, max_row)
    rows = []
    prev = bytes(stride)
    off = 0
    for _ in range(need_rows):
        ftype = raw[off]
        off += 1
        src = raw[off : off + stride]
        off += stride
        if ftype == 0:
            cur = src
        elif ftype == 1:
            buf = bytearray(src)
            for i in range(bpp, stride):
                buf[i] = (buf[i] + buf[i - bpp]) & 0xFF
            cur = bytes(buf)
        elif ftype == 2:
            cur = bytes((src[i] + prev[i]) & 0xFF for i in range(stride))
        elif ftype == 3:
            buf = bytearray(src)
            for i in range(stride):
                left = buf[i - bpp] if i >= bpp else 0
                buf[i] = (buf[i] + ((left + prev[i]) >> 1)) & 0xFF
            cur = bytes(buf)
        elif ftype == 4:
            buf = bytearray(src)
            for i in range(stride):
                left = buf[i - bpp] if i >= bpp else 0
                up = prev[i]
                ul = prev[i - bpp] if i >= bpp else 0
                buf[i] = (buf[i] + _paeth_predictor(left, up, ul)) & 0xFF
            cur = bytes(buf)
        else:
            raise ValueError(f"unsupported PNG filter type {ftype} in {path}")
        rows.append(cur)
        prev = cur
    return width, height, bpp, rows


def _read_state_space_strict(state_path, label):
    if not state_path or not os.path.isfile(state_path):
        return False, f"missing {label} mobile_state.json ({state_path or 'unset'})", None
    try:
        with open(state_path, "r", encoding="utf-8") as f:
            doc = json.load(f)
    except (OSError, ValueError) as exc:
        return False, f"unreadable or corrupt {label} mobile_state.json: {exc}", None
    if not isinstance(doc, dict):
        return False, f"invalid {label} mobile_state.json root type: {type(doc).__name__}", None
    ver = doc.get("version")
    if type(ver) is not int or ver != 1:
        return False, f"invalid or missing {label} mobile_state.json v1 version: {ver!r}", None
    spaces = doc.get("spaces")
    if not isinstance(spaces, list) or len(spaces) == 0 or not all(isinstance(s, dict) for s in spaces):
        return False, f"missing or invalid {label} v1 spaces list in mobile_state.json", None
    tab_snapshot = doc.get("tab_snapshot")
    if not isinstance(tab_snapshot, dict) or not isinstance(tab_snapshot.get("tabs"), list):
        return False, f"missing or invalid {label} v1 tab_snapshot.tabs list in mobile_state.json", None
    sid = doc.get("active_space_id")
    if not isinstance(sid, str) or not sid.strip() or sid != sid.strip():
        return False, f"missing or blank {label} v1 active_space_id: {sid!r}", None
    if sid.lower() == "space-incognito" or "incognito" in sid.lower():
        return False, f"unexpected incognito active_space_id persisted in {label} mobile_state.json: {sid!r}", None
    matched_spaces = []
    for sp in spaces:
        sp_id = sp.get("id")
        if sp_id == "space-incognito" or sp.get("kind") == "incognito" or sp.get("is_incognito") is True:
            if sp_id == sid:
                return False, f"active_space_id '{sid}' matched incognito space in {label} mobile_state.json", None
            return False, f"leaked incognito space in {label} mobile_state.json spaces", None
        if sp_id == sid:
            matched_spaces.append(sp)
    if len(matched_spaces) != 1:
        return False, (
            f"{label} mobile_state.json active_space_id '{sid}' matched {len(matched_spaces)} spaces (expected 1)"
        ), None
    return True, "", sid


def _parse_window_descriptor(inside):
    parts = (inside or "").strip().split()
    if len(parts) < 2:
        return None, ""
    win_id = parts[0]
    rest = parts[1:]
    if rest and re.match(r"^u\d+$", rest[0]):
        rest = rest[1:]
    title = " ".join(rest).strip()
    return win_id, title


def _window_title_matches_app(title, app_id):
    return title == app_id or title.startswith(app_id + "/")


def _extract_window_flag_secure(window_lines):
    # Only scan mAttrs=... / mAttrs{...} and its indented continuation lines inside the matched window block.
    # Never read flags= from child records such as InsetsSource.
    attrs_lines = []
    in_attrs = False
    attrs_indent = 0
    brace_depth = 0
    saw_open_brace = False
    for line in window_lines:
        if not in_attrs:
            am = re.search(r"\bmAttrs\s*(?:=|\{)", line)
            if not am:
                continue
            in_attrs = True
            attrs_indent = len(line) - len(line.lstrip(" \t"))
            frag = line[am.start() :]
            attrs_lines.append(frag)
            if "{" in frag:
                saw_open_brace = True
                brace_depth = frag.count("{") - frag.count("}")
                if brace_depth <= 0:
                    in_attrs = False
                    saw_open_brace = False
                    brace_depth = 0
        else:
            stripped = line.strip()
            if not stripped or "InsetsSource" in line:
                in_attrs = False
                saw_open_brace = False
                brace_depth = 0
                continue
            cur_indent = len(line) - len(line.lstrip(" \t"))
            if not saw_open_brace and cur_indent <= attrs_indent:
                in_attrs = False
                continue
            if saw_open_brace and cur_indent <= attrs_indent and not stripped.startswith("}"):
                in_attrs = False
                saw_open_brace = False
                brace_depth = 0
                continue
            attrs_lines.append(line)
            if saw_open_brace:
                brace_depth += line.count("{") - line.count("}")
                if brace_depth <= 0:
                    in_attrs = False
                    saw_open_brace = False
                    brace_depth = 0

    saw_flags = False
    is_secure = False
    for line in attrs_lines:
        for fm in WINDOW_FLAGS_CLAUSE_RE.finditer(line):
            clause = fm.group(1).strip()
            # Stop before the next key=value attribute on the same line (e.g. pfl=, bhv=, vsysui=)
            next_kv = re.search(r"\s+[a-zA-Z_][a-zA-Z0-9_]*=", clause)
            if next_kv:
                clause = clause[: next_kv.start()].strip()
            if not clause:
                continue
            saw_flags = True
            hm = WINDOW_FLAGS_HEX_RE.match(clause)
            if hm:
                if (int(hm.group(1), 16) & 0x2000) != 0:
                    is_secure = True
            elif WINDOW_FLAGS_SECURE_SYM_RE.search(clause):
                is_secure = True
    return saw_flags, is_secure


def _inspect_android_focused_zan_window(window_dump, app_id, label):
    if window_dump is None or not window_dump.strip():
        return False, f"empty {label} dumpsys window output", None

    section_display_id = None
    display_id = None
    explicit_d0_focus = None
    fallback_d0_focus = None
    saw_non_d0_focus = False

    windows_by_id = {}
    in_window = False
    cur_win_id = None
    cur_win_title = ""
    cur_win_section_disp = None
    cur_win_indent = 0
    cur_win_lines = []

    def _flush_win():
        nonlocal in_window, cur_win_id, cur_win_title, cur_win_section_disp, cur_win_indent, cur_win_lines
        if not in_window:
            return
        text = "\n".join(cur_win_lines)
        dfm = DISPLAY_ID_FIELD_RE.search(text)
        wdisp = int(dfm.group(1)) if dfm else cur_win_section_disp
        saw_flags, is_secure = _extract_window_flag_secure(cur_win_lines)
        if cur_win_id is not None:
            windows_by_id.setdefault(cur_win_id, []).append(
                {
                    "win_id": cur_win_id,
                    "title": cur_win_title,
                    "display_id": wdisp,
                    "has_flags": saw_flags,
                    "is_secure": is_secure,
                }
            )
        in_window = False
        cur_win_id = None
        cur_win_title = ""
        cur_win_section_disp = None
        cur_win_indent = 0
        cur_win_lines = []

    for line in window_dump.splitlines():
        hdr_kind, hdr_id = _parse_display_header(line)
        if hdr_kind is not None:
            _flush_win()
            section_display_id = hdr_id if hdr_kind == "display" else None
            display_id = section_display_id
            continue
        wm = WINDOW_HEADER_RE.match(line)
        if wm:
            _flush_win()
            wid, wtitle = _parse_window_descriptor(wm.group(1))
            in_window = True
            cur_win_id = wid
            cur_win_title = wtitle
            cur_win_section_disp = section_display_id
            cur_win_indent = len(line) - len(line.lstrip(" \t"))
            cur_win_lines = [line]
            continue
        if in_window:
            line_indent = len(line) - len(line.lstrip(" \t"))
            if not line.strip() or line_indent <= cur_win_indent or WINDOW_FOCUS_RE.search(line):
                _flush_win()
            else:
                cur_win_lines.append(line)
                continue
        dfm = DISPLAY_ID_FIELD_RE.search(line)
        if dfm:
            display_id = int(dfm.group(1))
        fm = WINDOW_FOCUS_RE.search(line)
        if fm:
            fval = fm.group(1).strip()
            if display_id == 0:
                explicit_d0_focus = fval
            elif display_id is None:
                fallback_d0_focus = fval
            else:
                saw_non_d0_focus = True

    _flush_win()

    focus_on_d0 = explicit_d0_focus is not None
    focus_val = explicit_d0_focus if focus_on_d0 else fallback_d0_focus
    if focus_val is None:
        if saw_non_d0_focus:
            return False, f"{label}: Display #0 mCurrentFocus missing (only secondary display focus found)", None
        return False, f"{label}: Display #0 mCurrentFocus missing in dumpsys window", None
    if focus_val == "null":
        return False, f"{label}: Display #0 mCurrentFocus=null", None
    if not (focus_val.startswith("Window{") and focus_val.endswith("}")):
        return False, f"{label}: unparseable Display #0 mCurrentFocus={focus_val!r}", None

    win_id, title = _parse_window_descriptor(focus_val[len("Window{") : -1])
    if not win_id or not _window_title_matches_app(title, app_id):
        return False, (
            f"{label}: Display #0 mCurrentFocus is '{title or focus_val}', not exact app '{app_id}'"
        ), None

    candidates = [
        rec for rec in windows_by_id.get(win_id, [])
        if _window_title_matches_app(rec["title"], app_id)
        and (rec["display_id"] == 0 or (rec["display_id"] is None and focus_on_d0))
    ]
    if not candidates:
        return False, (
            f"{label}: Display #0 focused window Window{{{win_id} {title}}} block missing or lacks Display #0 ownership in dumpsys window"
        ), None
    with_flags = [rec for rec in candidates if rec["has_flags"]]
    if not with_flags:
        return False, (
            f"{label}: Display #0 focused window Window{{{win_id} {title}}} missing mAttrs layout flags (fl=/flags=)"
        ), None
    rec = with_flags[0]
    return True, "", {
        "win_id": win_id,
        "title": title,
        "is_secure": rec["is_secure"],
    }


def _sample_region_metrics(rows1, bpp1, rows2, bpp2, x0, x1, y0, y1):
    step_x = max(1, (x1 - x0) // 180)
    step_y = max(1, (y1 - y0) // 240)
    total = 0
    changed = 0
    before_luma_sum = 0.0
    after_luma_sum = 0.0
    before_trans = 0
    after_trans = 0
    for y in range(y0, y1, step_y):
        r1_row = rows1[y]
        r2_row = rows2[y]
        for x in range(x0, x1, step_x):
            i1 = x * bpp1
            i2 = x * bpp2
            r1, g1, b1 = r1_row[i1], r1_row[i1 + 1], r1_row[i1 + 2]
            r2, g2, b2 = r2_row[i2], r2_row[i2 + 1], r2_row[i2 + 2]
            if bpp1 == 4 and r1_row[i1 + 3] < 255:
                before_trans += 1
            if bpp2 == 4 and r2_row[i2 + 3] < 255:
                after_trans += 1
            if max(abs(r1 - r2), abs(g1 - g2), abs(b1 - b2)) >= 12:
                changed += 1
            before_luma_sum += (0.2126 * r1 + 0.7152 * g1 + 0.0722 * b1) / 255.0
            after_luma_sum += (0.2126 * r2 + 0.7152 * g2 + 0.0722 * b2) / 255.0
            total += 1
    if total == 0:
        return None
    return {
        "changed_ratio": changed / total,
        "before_luma": before_luma_sum / total,
        "after_luma": after_luma_sum / total,
        "before_trans_ratio": before_trans / total,
        "after_trans_ratio": after_trans / total,
    }


def verify_incognito_switch(
    before_png,
    after_png,
    before_state_path=None,
    after_state_path=None,
    spaces_row_y_px=None,
    before_focus_dump=None,
    after_focus_dump=None,
    app_id="surf.afk.zan",
):
    bf_ok, bf_err, before_win = _inspect_android_focused_zan_window(before_focus_dump, app_id, "before-incognito")
    if not bf_ok:
        return False, bf_err, {}
    af_ok, af_err, after_win = _inspect_android_focused_zan_window(after_focus_dump, app_id, "after-incognito")
    if not af_ok:
        return False, af_err, {}
    if before_win["win_id"] != after_win["win_id"]:
        return False, (
            f"focused Zan window changed across Incognito gesture "
            f"(before=Window{{{before_win['win_id']}}}, after=Window{{{after_win['win_id']}}})"
        ), {}
    if before_win["is_secure"]:
        return False, (
            f"before-incognito focused window Window{{{before_win['win_id']}}} already had FLAG_SECURE set "
            f"(expected regular Space before switch)"
        ), {}
    if not after_win["is_secure"]:
        return False, (
            f"still on regular Space: focused window Window{{{after_win['win_id']}}} did not transition "
            f"FLAG_SECURE false->true"
        ), {}

    b_ok, b_err, before_space = _read_state_space_strict(before_state_path, "before-incognito")
    if not b_ok:
        return False, b_err, {}
    a_ok, a_err, after_space = _read_state_space_strict(after_state_path, "after-incognito")
    if not a_ok:
        return False, a_err, {}

    if after_space != before_space:
        return False, (
            f"persisted active_space_id changed from '{before_space}' to regular space '{after_space}' "
            f"instead of Incognito"
        ), {"before_space": before_space, "after_space": after_space}

    try:
        w1, h1, bpp1, rows1 = _decode_png_rgb_rows(before_png)
        w2, h2, bpp2, rows2 = _decode_png_rgb_rows(after_png)
    except (OSError, ValueError, zlib.error, struct.error) as exc:
        return False, f"unreadable screenshot: {exc}", {}
    if (w1, h1) != (w2, h2) or w1 < 16 or h1 < 16:
        return False, f"screenshot dimensions mismatch or too small: before={w1}x{h1}, after={w2}x{h2}", {}

    if spaces_row_y_px is not None and 0 < int(spaces_row_y_px) < h1:
        row_center = int(spaces_row_y_px)
    else:
        row_center = int(h1 * 0.08)
    half_band = max(4, min(int(h1 * 0.04), max(6, int(h1 * 0.02))))
    pill_y0 = max(0, row_center - half_band)
    pill_y1 = min(h1, max(pill_y0 + 1, row_center + half_band))
    pill_x0 = int(w1 * 0.04)
    pill_x1 = max(pill_x0 + 1, int(w1 * 0.96))
    pill_rx0 = int(w1 * 0.50)

    content_y0 = min(h1 - 4, max(pill_y1 + 2, int(h1 * 0.14)))
    content_y1 = max(content_y0 + 1, int(h1 * 0.85))
    content_x0 = int(w1 * 0.05)
    content_x1 = max(content_x0 + 1, int(w1 * 0.95))

    pill_m = _sample_region_metrics(rows1, bpp1, rows2, bpp2, pill_x0, pill_x1, pill_y0, pill_y1)
    pill_right_m = _sample_region_metrics(rows1, bpp1, rows2, bpp2, pill_rx0, pill_x1, pill_y0, pill_y1)
    content_m = _sample_region_metrics(rows1, bpp1, rows2, bpp2, content_x0, content_x1, content_y0, content_y1)
    if pill_m is None or pill_right_m is None or content_m is None:
        return False, "empty comparison ROI for incognito switch verification", {}

    for label, m in (("pill-row", pill_m), ("content", content_m)):
        if m["before_trans_ratio"] > 0.05 or m["after_trans_ratio"] > 0.05:
            return False, (
                f"abnormal transparent RGBA screenshot in {label} ROI "
                f"(before_trans={m['before_trans_ratio']:.3f}, after_trans={m['after_trans_ratio']:.3f})"
            ), {}

    secure_black_frame = pill_m["after_luma"] <= 0.02 and content_m["after_luma"] <= 0.02
    metrics = {
        "window_id": after_win["win_id"],
        "flag_secure_transition": "false->true",
        "secure_black_frame": secure_black_frame,
        "changed_ratio": round(content_m["changed_ratio"], 4),
        "before_luma": round(content_m["before_luma"], 4),
        "after_luma": round(content_m["after_luma"], 4),
        "pill_changed_ratio": round(pill_m["changed_ratio"], 4),
        "pill_right_changed_ratio": round(pill_right_m["changed_ratio"], 4),
        "pill_after_luma": round(pill_m["after_luma"], 4),
        "before_space": before_space,
        "after_space": after_space,
    }
    if not secure_black_frame:
        if pill_m["changed_ratio"] < 0.06 or pill_right_m["changed_ratio"] < 0.06:
            return False, (
                f"still on regular Space (top Spaces pill row at y={row_center} did not transition to Incognito pill: "
                f"pill_changed={pill_m['changed_ratio']:.3f}, pill_right_changed={pill_right_m['changed_ratio']:.3f}, "
                f"persisted_space={after_space})"
            ), metrics
        if pill_m["after_luma"] > 0.35:
            return False, (
                f"top Spaces pill row not in dark Incognito theme (pill_after_luma={pill_m['after_luma']:.3f} > 0.350, "
                f"persisted_space={after_space})"
            ), metrics
        if content_m["changed_ratio"] < 0.08:
            return False, (
                f"still on regular Space (content region unchanged after Incognito gesture: "
                f"changed_ratio={content_m['changed_ratio']:.3f} < 0.080, before_luma={content_m['before_luma']:.3f}, "
                f"after_luma={content_m['after_luma']:.3f}, persisted_space={after_space})"
            ), metrics
        if content_m["after_luma"] > 0.35:
            return False, (
                f"not in dark Incognito Space (after_luma={content_m['after_luma']:.3f} > 0.350, "
                f"before_luma={content_m['before_luma']:.3f}, changed_ratio={content_m['changed_ratio']:.3f}, "
                f"persisted_space={after_space})"
            ), metrics
    return True, (
        f"window={after_win['win_id']}, flag_secure=false->true, secure_black_frame={str(secure_black_frame).lower()}, "
        f"pill_changed={pill_m['changed_ratio']:.3f}, changed_ratio={content_m['changed_ratio']:.3f}, "
        f"before_luma={content_m['before_luma']:.3f}, after_luma={content_m['after_luma']:.3f}, "
        f"persisted_space={after_space}"
    ), metrics


# How far down an iPhone held upright keeps its screen's head clear, in points, by how tall the screen is.
IOS_SAFE_TOPS = {812: 44, 844: 47, 852: 59, 874: 62, 896: 48, 926: 47, 932: 59, 956: 62}


def ios_spaces_row_y(ios_h):
    # A screen with a home button has a 20pt status bar; a pad's is 24pt; a phone not listed is taken as the commonest.
    h = int(ios_h)
    safe_top = 20 if h <= 736 else 24 if h >= 1000 else IOS_SAFE_TOPS.get(h, 59)
    return spaces_row_y(safe_top)


def compute_android_search_field_y(window_dump, screen_w, screen_h, input_method_dump="", density=None):
    sw = int(screen_w) if screen_w is not None else None
    sh = int(screen_h)
    dpi = android_search_dpi(screen_w, screen_h, density)
    # The field's middle stands 40pt under its panel's head, 262pt over the panel's foot (the keyboard's head, or the
    # screen's foot).
    offset = (262 * dpi) // 160
    default_y = sh - offset
    ime_top = parse_android_ime_top(window_dump, sw, sh, input_method_dump=input_method_dump)
    if ime_top is None:
        return default_y, None
    # A window too short for the whole 302pt panel squeezes it under the search's head: the field goes no higher than that.
    target_y = max(android_search_head_foot(window_dump, sh, dpi) + (40 * dpi) // 160, ime_top - offset)
    if target_y >= ime_top or target_y >= sh:
        return default_y, None
    return target_y, ime_top


AB_METRICS = ("first_request_ms", "first_visible_ms")


def _parse_finite_nonneg_float(raw, label):
    if isinstance(raw, bool):
        raise ValueError(f"{label} must be a finite number >= 0, got {raw!r}")
    if isinstance(raw, (int, float)):
        fval = float(raw)
    elif isinstance(raw, str):
        s = raw.strip()
        if not s:
            raise ValueError(f"{label} must be a finite number >= 0, got {raw!r}")
        try:
            fval = float(s)
        except ValueError:
            raise ValueError(f"{label} must be a finite number >= 0, got {raw!r}")
    else:
        raise ValueError(f"{label} must be a finite number >= 0, got {raw!r}")
    if not math.isfinite(fval) or fval < 0.0:
        raise ValueError(f"{label} must be a finite number >= 0, got {raw!r}")
    return fval


def _exact_median_decimal(vals):
    ordered = sorted(Decimal(str(x)) for x in vals)
    mid = len(ordered) // 2
    if len(ordered) % 2 == 1:
        return ordered[mid]
    return (ordered[mid - 1] + ordered[mid]) / Decimal(2)


def _sample_stats(vals):
    n = len(vals)
    if n < 2:
        raise ValueError(f"need at least 2 samples to compute sample SD, got {n}")
    ordered = sorted(vals)
    mid = n // 2
    try:
        median = ordered[mid] if (n % 2 == 1) else (ordered[mid - 1] + ordered[mid]) / 2.0
        mean = math.fsum(vals) / float(n)
        var = math.fsum((x - mean) ** 2 for x in vals) / float(n - 1)
        sd = math.sqrt(var)
    except OverflowError:
        raise ValueError("numeric overflow while computing sample statistics")
    if not (math.isfinite(median) and math.isfinite(mean) and math.isfinite(sd)):
        raise ValueError("non-finite result (overflow) while computing sample statistics")
    return {
        "count": n,
        "median_ms": median,
        "mean_ms": mean,
        "sd_ms": sd,
    }


def _round_stats_for_output(st):
    return {
        "count": st["count"],
        "median_ms": round(st["median_ms"], 4),
        "mean_ms": round(st["mean_ms"], 4),
        "sd_ms": round(st["sd_ms"], 4),
    }


def _extract_finite_nonneg_float(obj, key, ctx):
    if key not in obj:
        raise ValueError(f"missing required metric '{key}' in {ctx}")
    val = obj[key]
    if isinstance(val, bool) or not isinstance(val, (int, float)):
        raise ValueError(f"metric '{key}' in {ctx} must be a finite number, got {val!r}")
    return _parse_finite_nonneg_float(val, f"metric '{key}' in {ctx}")


def build_coldstart_ab_spec(pairs_per_direction=5, threshold_ms=50.0):
    if isinstance(pairs_per_direction, bool) or not isinstance(pairs_per_direction, int) or pairs_per_direction <= 0:
        raise ValueError("pairs_per_direction must be a positive integer")
    thresh = _parse_finite_nonneg_float(threshold_ms, "threshold_ms")
    schedule = []
    pair_idx = 0
    for i in range(pairs_per_direction):
        pair_idx += 1
        schedule.append({"pair": pair_idx, "order": "forward", "sequence": ["a", "b"]})
        pair_idx += 1
        schedule.append({"pair": pair_idx, "order": "reverse", "sequence": ["b", "a"]})
    return {
        "schema_version": 1,
        "pairs_per_direction": pairs_per_direction,
        "total_pairs": pairs_per_direction * 2,
        "threshold_ms": thresh,
        "schedule": schedule,
        "example_input": {
            "platform": "android",
            "threshold_ms": thresh,
            "ime": "com.google.android.inputmethod.latin/com.android.inputmethod.latin.LatinIME",
            "a": {"label": "baseline", "sha": "<40-char-sha>", "log_path": "out/a.log"},
            "b": {"label": "candidate", "sha": "<40-char-sha>", "log_path": "out/b.log"},
            "pairs": [
                {
                    "order": "forward",
                    "a": {"first_request_ms": 420.0, "first_visible_ms": 640.0, "log_path": "out/p1-a.log"},
                    "b": {"first_request_ms": 430.0, "first_visible_ms": 655.0, "log_path": "out/p1-b.log"},
                },
                {
                    "order": "reverse",
                    "a": {"first_request_ms": 415.0, "first_visible_ms": 635.0, "log_path": "out/p2-a.log"},
                    "b": {"first_request_ms": 425.0, "first_visible_ms": 648.0, "log_path": "out/p2-b.log"},
                },
            ],
        },
    }


_FORWARD_ALIASES = frozenset({"forward", "baseline-first", "baseline_first", "a-first", "a_first", "ab", "a->b"})
_REVERSE_ALIASES = frozenset({"reverse", "candidate-first", "candidate_first", "b-first", "b_first", "ba", "b->a"})


def _parse_pair_direction(pair, idx):
    found = []
    for key in ("order", "direction", "phase"):
        if key in pair:
            found.append((key, pair[key]))
    if not found:
        return None
    normalized = set()
    for key, raw_val in found:
        if not isinstance(raw_val, str):
            raise ValueError(f"pairs[{idx}].{key} must be 'forward' or 'reverse', got {raw_val!r}")
        token = raw_val.strip().lower()
        if token in _FORWARD_ALIASES:
            normalized.add("forward")
        elif token in _REVERSE_ALIASES:
            normalized.add("reverse")
        else:
            raise ValueError(f"pairs[{idx}].{key} must be 'forward' or 'reverse', got {raw_val!r}")
    if len(normalized) > 1:
        raise ValueError(f"pairs[{idx}] has conflicting direction fields: {found!r}")
    return next(iter(normalized))


def _direction_median_summary(a_vals, b_vals, thresh_dec, ctx):
    try:
        a_med_dec = _exact_median_decimal(a_vals)
        b_med_dec = _exact_median_decimal(b_vals)
        delta_med_dec = b_med_dec - a_med_dec
        raw_a_med = float(a_med_dec)
        raw_b_med = float(b_med_dec)
        raw_delta_med = float(delta_med_dec)
        raw_delta_pct = (
            float((delta_med_dec / a_med_dec) * Decimal(100)) if a_med_dec > 0 else None
        )
    except OverflowError:
        raise ValueError(f"numeric overflow while computing directional medians for '{ctx}'")
    for chk_name, chk_val in (
        ("a_median_ms", raw_a_med),
        ("b_median_ms", raw_b_med),
        ("delta_median_ms", raw_delta_med),
        ("delta_median_pct", raw_delta_pct),
    ):
        if chk_val is not None and not math.isfinite(chk_val):
            raise ValueError(f"non-finite {chk_name} (overflow) for '{ctx}'")
    regressed = delta_med_dec > thresh_dec
    summary = {
        "count": len(a_vals),
        "a_median_ms": round(raw_a_med, 4),
        "b_median_ms": round(raw_b_med, 4),
        "delta_median_ms": round(raw_delta_med, 4),
        "delta_median_pct": round(raw_delta_pct, 2) if raw_delta_pct is not None else None,
        "status": "FAIL" if regressed else "PASS",
    }
    return summary, delta_med_dec, regressed


def summarize_coldstart_ab(raw_data, threshold_ms_override=None):
    if not isinstance(raw_data, dict):
        raise ValueError("ab-summary input must be a JSON object")
    pairs = raw_data.get("pairs")
    if not isinstance(pairs, list) or len(pairs) == 0:
        raise ValueError("ab-summary input 'pairs' must be a non-empty list")

    raw_thresh = raw_data.get("threshold_ms", 50.0) if threshold_ms_override is None else threshold_ms_override
    if threshold_ms_override is None and isinstance(raw_thresh, str):
        raise ValueError(f"threshold_ms must be a finite number >= 0, got {raw_thresh!r}")
    threshold_ms = _parse_finite_nonneg_float(raw_thresh, "threshold_ms")

    forward_count = 0
    reverse_count = 0
    undirected_count = 0
    pair_dirs = []
    seen_metrics = set()
    for idx, pair in enumerate(pairs):
        if not isinstance(pair, dict):
            raise ValueError(f"pairs[{idx}] must be an object")
        direction = _parse_pair_direction(pair, idx)
        pair_dirs.append(direction)
        if direction == "forward":
            forward_count += 1
        elif direction == "reverse":
            reverse_count += 1
        else:
            undirected_count += 1
        for side in ("a", "b"):
            side_obj = pair.get(side)
            if not isinstance(side_obj, dict):
                raise ValueError(f"pairs[{idx}].{side} is missing or not an object")
            for mk in AB_METRICS:
                if mk in side_obj:
                    seen_metrics.add(mk)

    has_directions = (forward_count + reverse_count) > 0
    if has_directions and undirected_count > 0:
        raise ValueError(
            f"mixed directed and undirected pairs: forward={forward_count}, reverse={reverse_count}, undirected={undirected_count}"
        )
    if has_directions:
        if forward_count == 0 or reverse_count == 0:
            raise ValueError(
                f"bidirectional samples required: got forward={forward_count}, reverse={reverse_count}"
            )
        if forward_count != reverse_count:
            raise ValueError(
                f"unbalanced bidirectional pair counts: forward={forward_count} != reverse={reverse_count}"
            )
    if not seen_metrics:
        raise ValueError(f"no supported metrics found (expected at least one of {', '.join(AB_METRICS)})")

    ordered_metrics = [m for m in AB_METRICS if m in seen_metrics]
    metrics_out = {}
    report_alerts = []
    any_reversal = False
    all_pass = True
    thresh_dec = Decimal(str(threshold_ms))
    for mk in ordered_metrics:
        a_vals = []
        b_vals = []
        f_a_vals = []
        f_b_vals = []
        r_a_vals = []
        r_b_vals = []
        for idx, pair in enumerate(pairs):
            av = _extract_finite_nonneg_float(pair["a"], mk, f"pairs[{idx}].a")
            bv = _extract_finite_nonneg_float(pair["b"], mk, f"pairs[{idx}].b")
            a_vals.append(av)
            b_vals.append(bv)
            if pair_dirs[idx] == "forward":
                f_a_vals.append(av)
                f_b_vals.append(bv)
            elif pair_dirs[idx] == "reverse":
                r_a_vals.append(av)
                r_b_vals.append(bv)
        a_raw_st = _sample_stats(a_vals)
        b_raw_st = _sample_stats(b_vals)
        try:
            a_med_dec = _exact_median_decimal(a_vals)
            b_med_dec = _exact_median_decimal(b_vals)
            delta_med_dec = b_med_dec - a_med_dec
            raw_delta_med = float(delta_med_dec)
            raw_delta_mean = b_raw_st["mean_ms"] - a_raw_st["mean_ms"]
            raw_delta_med_pct = (
                float((delta_med_dec / a_med_dec) * Decimal(100)) if a_med_dec > 0 else None
            )
            raw_delta_mean_pct = (
                (raw_delta_mean / a_raw_st["mean_ms"]) * 100.0 if a_raw_st["mean_ms"] > 0.0 else None
            )
        except OverflowError:
            raise ValueError(f"numeric overflow while computing deltas for '{mk}'")
        for chk_name, chk_val in (
            ("delta_median_ms", raw_delta_med),
            ("delta_mean_ms", raw_delta_mean),
            ("delta_median_pct", raw_delta_med_pct),
            ("delta_mean_pct", raw_delta_mean_pct),
        ):
            if chk_val is not None and not math.isfinite(chk_val):
                raise ValueError(f"non-finite {chk_name} (overflow) for '{mk}'")
        combined_passed = delta_med_dec <= thresh_dec
        combined_summary = {
            "count": len(a_vals),
            "a_median_ms": round(float(a_med_dec), 4),
            "b_median_ms": round(float(b_med_dec), 4),
            "delta_median_ms": round(raw_delta_med, 4),
            "delta_median_pct": round(raw_delta_med_pct, 2) if raw_delta_med_pct is not None else None,
            "status": "PASS" if combined_passed else "FAIL",
        }
        metric_alerts = []
        direction_reversal = False
        directions_obj = None
        if has_directions:
            f_summary, f_delta_dec, f_regressed = _direction_median_summary(
                f_a_vals, f_b_vals, thresh_dec, f"{mk}:forward"
            )
            r_summary, r_delta_dec, r_regressed = _direction_median_summary(
                r_a_vals, r_b_vals, thresh_dec, f"{mk}:reverse"
            )
            opposite_sign = (f_delta_dec > 0 and r_delta_dec < 0) or (f_delta_dec < 0 and r_delta_dec > 0)
            direction_reversal = opposite_sign and abs(f_delta_dec) > thresh_dec and abs(r_delta_dec) > thresh_dec
            if direction_reversal:
                any_reversal = True
                metric_alerts.append("DIRECTION_REVERSAL")
                f_pct = f" ({f_summary['delta_median_pct']:+.2f}%)" if f_summary["delta_median_pct"] is not None else ""
                r_pct = f" ({r_summary['delta_median_pct']:+.2f}%)" if r_summary["delta_median_pct"] is not None else ""
                c_pct = f" ({combined_summary['delta_median_pct']:+.2f}%)" if combined_summary["delta_median_pct"] is not None else ""
                report_alerts.append(
                    f"DIRECTION_REVERSAL on {mk}: "
                    f"forward={f_summary['delta_median_ms']:+.1f}ms{f_pct}, "
                    f"reverse={r_summary['delta_median_ms']:+.1f}ms{r_pct}, "
                    f"combined={combined_summary['delta_median_ms']:+.1f}ms{c_pct} "
                    f"(threshold={threshold_ms:.1f}ms)"
                )
            if f_regressed:
                metric_alerts.append("FORWARD_REGRESSION")
                report_alerts.append(
                    f"FORWARD_REGRESSION on {mk}: forward={f_summary['delta_median_ms']:+.1f}ms > {threshold_ms:.1f}ms"
                )
            if r_regressed:
                metric_alerts.append("REVERSE_REGRESSION")
                report_alerts.append(
                    f"REVERSE_REGRESSION on {mk}: reverse={r_summary['delta_median_ms']:+.1f}ms > {threshold_ms:.1f}ms"
                )
            directions_obj = {
                "forward": f_summary,
                "reverse": r_summary,
                "combined": combined_summary,
            }
            passed = combined_passed and (not direction_reversal) and (not f_regressed) and (not r_regressed)
        else:
            passed = combined_passed
        if not passed:
            all_pass = False
        metric_entry = {
            "a_raw_ms": a_vals,
            "b_raw_ms": b_vals,
            "a": _round_stats_for_output(a_raw_st),
            "b": _round_stats_for_output(b_raw_st),
            "delta_median_ms": round(raw_delta_med, 4),
            "delta_median_pct": round(raw_delta_med_pct, 2) if raw_delta_med_pct is not None else None,
            "delta_mean_ms": round(raw_delta_mean, 4),
            "delta_mean_pct": round(raw_delta_mean_pct, 2) if raw_delta_mean_pct is not None else None,
            "threshold_ms": threshold_ms,
            "combined": combined_summary,
            "direction_reversal": direction_reversal,
            "alerts": metric_alerts,
            "status": "PASS" if passed else "FAIL",
        }
        if directions_obj is not None:
            metric_entry["directions"] = directions_obj
        metrics_out[mk] = metric_entry

    meta_a = raw_data.get("a") if isinstance(raw_data.get("a"), dict) else {}
    meta_b = raw_data.get("b") if isinstance(raw_data.get("b"), dict) else {}
    pair_counts = {
        "forward": forward_count,
        "reverse": reverse_count,
        "total": len(pairs),
    }
    if not has_directions:
        pair_counts["undirected"] = undirected_count
    return {
        "platform": raw_data.get("platform"),
        "ime": raw_data.get("ime"),
        "a": {
            "label": meta_a.get("label", "A"),
            "sha": meta_a.get("sha"),
            "log_path": meta_a.get("log_path"),
        },
        "b": {
            "label": meta_b.get("label", "B"),
            "sha": meta_b.get("sha"),
            "log_path": meta_b.get("log_path"),
        },
        "pair_counts": pair_counts,
        "threshold_ms": threshold_ms,
        "direction_reversal": any_reversal,
        "alerts": report_alerts,
        "verdict": "PASS" if all_pass else "FAIL",
        "metrics": metrics_out,
    }


def format_coldstart_ab_table(report):
    pc = report["pair_counts"]
    if pc.get("undirected"):
        pairs_label = f"{pc['total']} (undirected)"
    else:
        pairs_label = f"{pc['forward']}F+{pc['reverse']}R={pc['total']}"
    lines = [
        f"Cold-start A/B Summary [{report['verdict']}] "
        f"(platform={report.get('platform') or 'unknown'}, "
        f"pairs={pairs_label}, "
        f"threshold<={report['threshold_ms']:.1f}ms)",
        f"  A ({report['a'].get('label')}): sha={report['a'].get('sha') or '-'} log={report['a'].get('log_path') or '-'}",
        f"  B ({report['b'].get('label')}): sha={report['b'].get('sha') or '-'} log={report['b'].get('log_path') or '-'}",
    ]
    if report.get("ime"):
        lines.append(f"  IME: {report['ime']}")
    lines.append(
        "  metric             | A med (mean +/- SD)       | B med (mean +/- SD)       | delta med (ms / %)     | status"
    )
    lines.append(
        "  -------------------+---------------------------+---------------------------+------------------------+-------"
    )
    for mk, m in report["metrics"].items():
        a_s = m["a"]
        b_s = m["b"]
        pct_s = f"{m['delta_median_pct']:+.2f}%" if m["delta_median_pct"] is not None else "n/a"
        a_col = f"{a_s['median_ms']:.1f} ({a_s['mean_ms']:.1f} +/- {a_s['sd_ms']:.1f})"
        b_col = f"{b_s['median_ms']:.1f} ({b_s['mean_ms']:.1f} +/- {b_s['sd_ms']:.1f})"
        d_col = f"{m['delta_median_ms']:+.1f} ms ({pct_s})"
        status_col = m["status"]
        if m.get("alerts"):
            status_col = f"{status_col} [{','.join(m['alerts'])}]"
        lines.append(f"  {mk:<18} | {a_col:<25} | {b_col:<25} | {d_col:<22} | {status_col}")
        dirs = m.get("directions")
        if isinstance(dirs, dict):
            for dir_key in ("forward", "reverse", "combined"):
                ds = dirs.get(dir_key)
                if not isinstance(ds, dict):
                    continue
                dpct_s = f"{ds['delta_median_pct']:+.2f}%" if ds["delta_median_pct"] is not None else "n/a"
                label = f"  {dir_key} (n={ds['count']})"
                da_col = f"{ds['a_median_ms']:.1f}"
                db_col = f"{ds['b_median_ms']:.1f}"
                dd_col = f"{ds['delta_median_ms']:+.1f} ms ({dpct_s})"
                lines.append(f"  {label:<18} | {da_col:<25} | {db_col:<25} | {dd_col:<22} | {ds['status']}")
    for alert in report.get("alerts") or []:
        lines.append(f"  ALERT: {alert}")
    return "\n".join(lines)


def run_ime_and_ab_self_tests():
    # 1. Android IME top parser & dynamic search_y
    w, h = 1080, 2400
    default_y = h - 687  # 1713: 262pt at the 420dpi of a 1080-wide phone

    # API 34/35/36 InsetsSource visible=true (unbraced AOSP dump() + braced variants + ITYPE_IME)
    for tag, dump in (
        ("insets-aosp-unbraced", "InsetsSource id=3 type=ime frame=[0,1520][1080,2400] visible=true flags= sideHint=BOTTOM boundingRects=null"),
        ("insets-api36", "InsetsSource: {id=3, type=ime, frame=[0,1520][1080,2400], visible=true, sideHint=BOTTOM}"),
        ("insets-api35", "InsetsSource: {3 mType=ime mFrame=[0,1520][1080,2400] mVisible=true mFlags=}"),
        ("insets-api34", "InsetsSource: {mType=ITYPE_IME mFrame=[0,1520][1080,2400] mVisible=true}"),
    ):
        y, top = compute_android_search_field_y(dump, w, h)
        assert top == 1520 and y == 833, f"{tag}: got y={y}, top={top}"
        print(f"[self-test] PASS android-ime ({tag}): ime_top={top} -> search_y={y}")

    # The field by the display's own density and by a phone's logical size: 1080x2400 at 2.5x, 375x667 and 393x852 at 1x
    ime_25 = "InsetsSource id=3 type=ime frame=[0,1520][1080,2400] visible=true"
    assert compute_android_search_field_y(ime_25, w, h, density=400) == (865, 1520)
    assert compute_android_search_field_y("", w, h, density=400) == (1745, None)
    assert compute_android_search_field_y("", 375, 667, density=160) == (405, None)
    assert compute_android_search_field_y("", 393, 852, density=160) == (590, None)
    assert compute_android_search_field_y("InsetsSource id=3 type=ime frame=[0,407][375,667] visible=true", 375, 667, density=160) == (145, 407)

    # The Spaces' row: 23pt under the safe head on a screen with a 20pt status bar as under a tall one, by density
    for ios_h, want in ((667, 43), (736, 43), (852, 82), (874, 85), (1366, 47)):
        assert ios_spaces_row_y(ios_h) == want, f"ios {ios_h}: {ios_spaces_row_y(ios_h)}"
    bar_52 = "InsetsSource id=1 type=statusBars frame=[0,0][360,52] visible=true"
    assert compute_android_spaces_row_y(bar_52, 360, 800, density=160) == 75
    assert compute_android_spaces_row_y("", 360, 800, density=160) == 47
    assert compute_android_spaces_row_y("InsetsSource id=1 type=statusBars frame=[0,0][1080,136] visible=true", 1080, 2400, density=420) == 196
    assert compute_android_spaces_row_y("", 1080, 2400, density=420) == 123
    assert compute_android_spaces_row_y("Display #1 (init=1080x2400):\n  " + bar_52, 360, 800, density=160) == 47
    # Hidden statusBars (mVisible=false / visible=false) must be ignored
    assert compute_android_spaces_row_y("InsetsSource id=1 type=statusBars frame=[0,0][360,52] mVisible=false", 360, 800, density=160) == 47
    assert compute_android_spaces_row_y("InsetsSource id=1 type=statusBars frame=[0,0][360,52] visible=false", 360, 800, density=160) == 47
    # Union (max) of statusBars=24 and displayCutout=52 (both InsetsSource type=displayCutoutTop and DisplayCutout{insets=Rect(...)})
    bar_24 = "InsetsSource id=1 type=statusBars frame=[0,0][360,24] visible=true\n"
    cutout_src_52 = "InsetsSource id=4 type=displayCutoutTop frame=[0,0][360,52] visible=true"
    cutout_rect_52 = "  mDisplayCutout=DisplayCutout{insets=Rect(0, 52 - 0, 0) waterfall=Insets{left=0, top=0, right=0, bottom=0}}"
    assert android_status_bar_foot(bar_24 + cutout_src_52, 800, 160) == 52
    assert compute_android_spaces_row_y(bar_24 + cutout_src_52, 360, 800, density=160) == 75
    assert android_status_bar_foot(bar_24 + cutout_rect_52, 800, 160) == 52
    assert compute_android_spaces_row_y(bar_24 + cutout_rect_52, 360, 800, density=160) == 75
    # Android 36 1080x2400 @ 420dpi: 128px top cutout -> safe_top=128, spaces_row_y=128+60=188
    cutout_src_128 = "InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\nInsetsSource id=4 type=displayCutoutTop frame=[0,0][1080,128] visible=true"
    cutout_rect_128 = "InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n  mDisplayCutout=DisplayCutout{insets=Rect(0, 128 - 0, 0)}"
    assert compute_android_spaces_row_y(cutout_src_128, 1080, 2400, density=420) == 188
    assert compute_android_spaces_row_y(cutout_rect_128, 1080, 2400, density=420) == 188
    # Real pixel_6 Android 36 (1080x2400 @ 420dpi) dumpsys window & dumpsys display excerpts -> safe_top=128, spaces_row_y=188
    real_p6_win = (
        "WINDOW MANAGER DISPLAY CONTENTS (dumpsys window displays)\n"
        "  Display: mDisplayId=0 (organized)\n"
        "    InsetsState\n"
        "      mDisplayFrame=Rect(0, 0 - 1080, 2400)\n"
        "      mDisplayCutout=DisplayCutout{insets=Rect(0, 128 - 0, 0) waterfall=Insets{left=0, top=0, right=0, bottom=0} boundingRect={Bounds=[Rect(0, 0 - 0, 0), Rect(492, 0 - 610, 128), Rect(0, 0 - 0, 0), Rect(0, 0 - 0, 0)]} sideOverrides={}}\n"
        "        InsetsSource id=8d8f0000 type=statusBars frame=[0,0][1080,128] visible=true flags= sideHint=TOP boundingRects=null\n"
        "        InsetsSource id=27 type=displayCutout frame=[0,0][1080,128] visible=true flags= sideHint=TOP boundingRects=null\n"
    )
    real_p6_disp = (
        '  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:4619827259835644672", 1080 x 2400, '
        "density 420, 420.0 x 420.0 dpi, cutout DisplayCutout{insets=Rect(0, 128 - 0, 0) "
        "waterfall=Insets{left=0, top=0, right=0, bottom=0}}, type INTERNAL, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n"
    )
    ext_disp_only = (
        '  DisplayDeviceInfo{"HDMI": uniqueId="local:999", 1920 x 1080, '
        "cutout DisplayCutout{insets=Rect(0, 150 - 0, 0)}, type EXTERNAL}\n"
    )
    assert android_status_bar_foot(real_p6_win, 2400, 420) == 128
    assert compute_android_spaces_row_y(real_p6_win, 1080, 2400, density=420) == 188
    assert android_status_bar_foot(real_p6_disp, 2400, 420) == 128
    assert compute_android_spaces_row_y("InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\nWINDOW MANAGER DISPLAY\n" + real_p6_disp, 1080, 2400, density=420) == 188
    assert compute_android_spaces_row_y(ext_disp_only, 1080, 2400, density=420) == 123
    # Closed secondary internal cover screen (state OFF, cutout 210) must never override primary Pixel 6 (128 -> 188) in either order
    cover_off_disp = (
        '  DisplayDeviceInfo{"Cover Screen": uniqueId="local:999", 1080 x 2400, density 420, '
        "cutout DisplayCutout{insets=Rect(0, 210 - 0, 0)}, type INTERNAL, state OFF}\n"
    )
    assert android_status_bar_foot(real_p6_win, 2400, 420, display_dump=cover_off_disp + real_p6_disp) == 128
    assert compute_android_spaces_row_y(real_p6_win, 1080, 2400, density=420, display_dump=cover_off_disp + real_p6_disp) == 188
    assert compute_android_spaces_row_y(real_p6_win, 1080, 2400, density=420, display_dump=real_p6_disp + cover_off_disp) == 188
    assert compute_android_spaces_row_y("InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true", 1080, 2400, density=420, display_dump=cover_off_disp + real_p6_disp) == 188
    assert compute_android_spaces_row_y("InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true", 1080, 2400, density=420, display_dump=real_p6_disp + cover_off_disp) == 188
    assert compute_android_spaces_row_y("InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\nWINDOW MANAGER DISPLAY\n" + cover_off_disp + real_p6_disp, 1080, 2400, density=420) == 188
    assert compute_android_spaces_row_y("InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\nWINDOW MANAGER DISPLAY\n" + real_p6_disp + cover_off_disp, 1080, 2400, density=420) == 188
    assert compute_android_spaces_row_y(cover_off_disp, 1080, 2400, density=420) == 123
    # Active primary with explicit cutout null must never fall back to a second state-ON internal cover screen (cutout 210)
    primary_null_disp = (
        '  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:4619827259835644672", 1080 x 2400, density 420, '
        "cutout null, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n"
    )
    cover_on_disp = (
        '  DisplayDeviceInfo{"Cover Screen": uniqueId="local:999", 1080 x 2400, density 420, '
        "cutout DisplayCutout{insets=Rect(0, 210 - 0, 0)}, type INTERNAL, state ON}\n"
    )
    win_bar63_uid = (
        "  Display: mDisplayId=0 (organized)\n"
        '    uniqueId="local:4619827259835644672"\n'
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    assert android_status_bar_foot(win_bar63_uid, 2400, 420, display_dump=cover_on_disp + primary_null_disp) == 63
    assert compute_android_spaces_row_y(win_bar63_uid, 1080, 2400, density=420, display_dump=cover_on_disp + primary_null_disp) == 123
    assert compute_android_spaces_row_y(win_bar63_uid, 1080, 2400, density=420, display_dump=primary_null_disp + cover_on_disp) == 123
    assert compute_android_spaces_row_y("InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true", 1080, 2400, density=420, display_dump=cover_on_disp + primary_null_disp) == 123
    assert compute_android_spaces_row_y("InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true", 1080, 2400, density=420, display_dump=primary_null_disp + cover_on_disp) == 123
    assert compute_android_spaces_row_y(win_bar63_uid + "WINDOW MANAGER DISPLAY\n" + cover_on_disp + primary_null_disp, 1080, 2400, density=420) == 123
    assert compute_android_spaces_row_y(win_bar63_uid + "WINDOW MANAGER DISPLAY\n" + primary_null_disp + cover_on_disp, 1080, 2400, density=420) == 123
    # Window blocks with mDisplayId=1 listed before mDisplayId=0 must ignore display 1 and use display 0
    multi_disp_win = (
        "  Window #0 Window{aaa u0 StatusBar}:\n"
        "    mDisplayId=1\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][360,24] visible=true\n"
        "    mDisplayCutout=DisplayCutout{insets=Rect(0, 96 - 0, 0)}\n"
        "  Window #1 Window{bbb u0 StatusBar}:\n"
        "    mDisplayId=0\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][360,52] visible=true\n"
    )
    assert android_status_bar_foot(multi_disp_win, 800, 160) == 52
    assert compute_android_spaces_row_y(multi_disp_win, 360, 800, density=160) == 75
  # Verify inspect_android_spaces_row_y metadata & trust semantics + verify_incognito_switch
    info_notchless = inspect_android_spaces_row_y(
        "InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true",
        1080,
        2400,
        density=420,
        display_dump=primary_null_disp,
    )
    assert info_notchless["trusted"] is True and info_notchless["source"] == "window" and info_notchless["y"] == 123, info_notchless
    # window statusBars=63 alone without confirmed primary INTERNAL display must NOT be trusted (prevents early 123 fallback)
    info_unconfirmed_disp = inspect_android_spaces_row_y(
        "InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true",
        1080,
        2400,
        density=420,
        display_dump="",
    )
    assert info_unconfirmed_disp["trusted"] is False and info_unconfirmed_disp["source"] == "none", info_unconfirmed_disp
    info_unconfirmed_ext = inspect_android_spaces_row_y(
        "InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true",
        1080,
        2400,
        density=420,
        display_dump=ext_disp_only,
    )
    assert info_unconfirmed_ext["trusted"] is False and info_unconfirmed_ext["source"] == "none", info_unconfirmed_ext
    # UID conflict: display 0 uniqueId="local:1" AND Android 16 DisplayInfo `uniqueId "local:1"` (including on Display header line)
    # must never adopt local:9 INTERNAL cutout=210
    win_uid1 = (
        "  Display: mDisplayId=0 (organized)\n"
        '    uniqueId="local:1"\n'
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    win_uid1_a16 = (
        '  Display: mDisplayId=0 (organized) uniqueId "local:1"\n'
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    disp_uid9 = (
        '  DisplayDeviceInfo{"Other Screen": uniqueId="local:9", 1080 x 2400, density 420, '
        "cutout DisplayCutout{insets=Rect(0, 210 - 0, 0)}, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n"
    )
    disp_uid1 = (
        '  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:1", 1080 x 2400, density 420, '
        "cutout DisplayCutout{insets=Rect(0, 128 - 0, 0)}, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n"
    )
    for w_uid in (win_uid1, win_uid1_a16):
        info_uid_conflict = inspect_android_spaces_row_y(w_uid, 1080, 2400, density=420, display_dump=disp_uid9)
        assert info_uid_conflict["trusted"] is False and info_uid_conflict["source"] == "none" and info_uid_conflict["y"] != 270, info_uid_conflict
        info_uid_match = inspect_android_spaces_row_y(w_uid, 1080, 2400, density=420, display_dump=disp_uid9 + disp_uid1)
        assert info_uid_match["trusted"] is True and info_uid_match["source"] == "display" and info_uid_match["y"] == 188, info_uid_match

    # R4 P1: Display 1 UID exclusion when Display 0 lacks UID + Display 0 conflicting UIDs
    win_d0_no_uid = (
        "  Display: mDisplayId=0 (organized)\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    disp_d1_local9 = (
        "  Display 1:\n"
        '    mBaseDisplayInfo=DisplayInfo{"Cover", displayId 1, type INTERNAL, uniqueId "local:9"}\n'
        '  DisplayDeviceInfo{"Panel": uniqueId="local:9", 1080 x 2400, density 420, cutout DisplayCutout{insets=Rect(0, 210 - 0, 0)}, type INTERNAL, state ON}\n'
    )
    info_d1_excl = inspect_android_spaces_row_y(win_d0_no_uid, 1080, 2400, density=420, display_dump=disp_d1_local9)
    assert info_d1_excl["trusted"] is False and info_d1_excl["source"] == "none" and info_d1_excl["y"] != 270, info_d1_excl
    win_d0_dual_uid = (
        '  Display: mDisplayId=0 (organized) uniqueId "local:9"\n'
        '    mBaseDisplayInfo=DisplayInfo{"Built-in", displayId 0, uniqueId "local:1"}\n'
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    info_d0_dual = inspect_android_spaces_row_y(win_d0_dual_uid, 1080, 2400, density=420, display_dump=disp_uid9 + disp_uid1)
    assert info_d0_dual["trusted"] is False and info_d0_dual["source"] == "none" and info_d0_dual["y"] != 270, info_d0_dual
    # R5 P1: window non-zero cutout must NOT bypass primary UID conflict (intra-window dual UID & cross-dump Display 1 conflict)
    win_d0_dual_with_cutout = (
        win_d0_dual_uid + "    mDisplayCutout=DisplayCutout{insets=Rect(0, 210 - 0, 0)}\n"
    )
    info_d0_dual_cut = inspect_android_spaces_row_y(win_d0_dual_with_cutout, 1080, 2400, density=420, display_dump=disp_uid9 + disp_uid1)
    assert info_d0_dual_cut["trusted"] is False and info_d0_dual_cut["source"] == "none" and info_d0_dual_cut["y"] != 270, info_d0_dual_cut
    win_d0_cross_conflict = (
        '  Display: mDisplayId=0 (organized) uniqueId "local:9"\n'
        "    mDisplayCutout=DisplayCutout{insets=Rect(0, 210 - 0, 0)}\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    info_d0_cross_cut = inspect_android_spaces_row_y(win_d0_cross_conflict, 1080, 2400, density=420, display_dump=disp_d1_local9)
    assert info_d0_cross_cut["trusted"] is False and info_d0_cross_cut["source"] == "none" and info_d0_cross_cut["y"] != 270, info_d0_cross_cut
    win_d0_clean_cutout = (
        '  Display: mDisplayId=0 (organized) uniqueId "local:1"\n'
        "    mDisplayCutout=DisplayCutout{insets=Rect(0, 128 - 0, 0)}\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    info_d0_clean_cut = inspect_android_spaces_row_y(win_d0_clean_cutout, 1080, 2400, density=420, display_dump="")
    assert info_d0_clean_cut["trusted"] is True and info_d0_clean_cut["source"] == "window" and info_d0_clean_cut["y"] == 188, info_d0_clean_cut

    # Mixed single-quoted, double-quoted, and unquoted mUniqueId forms for the same Display 0 normalize to one UID
    win_a36_mixed_uid = (
        "  Display: mDisplayId=0 (organized)\n"
        "    mBaseDisplayInfo=DisplayInfo{\"Built-in Screen\", displayId 0, uniqueId 'local:4619827259835644672'}\n"
        "    mUniqueId=local:4619827259835644672\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    disp_a36_mixed_uid = (
        "  Display 0:\n"
        "    mBaseDisplayInfo=DisplayInfo{\"Built-in Screen\", displayId 0, uniqueId='local:4619827259835644672'}\n"
        "    mUniqueId=local:4619827259835644672\n"
        '  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:4619827259835644672", 1080 x 2400, density 420, '
        "cutout DisplayCutout{insets=Rect(0, 128 - 0, 0)}, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n"
    )
    info_a36_disp = inspect_android_spaces_row_y(win_a36_mixed_uid, 1080, 2400, density=420, display_dump=disp_a36_mixed_uid)
    assert info_a36_disp["trusted"] is True and info_a36_disp["source"] == "display" and info_a36_disp["y"] == 188, info_a36_disp
    win_a36_mixed_win_cutout = (
        win_a36_mixed_uid + "    mDisplayCutout=DisplayCutout{insets=Rect(0, 128 - 0, 0)}\n"
    )
    info_a36_win = inspect_android_spaces_row_y(win_a36_mixed_win_cutout, 1080, 2400, density=420, display_dump=disp_a36_mixed_uid)
    assert info_a36_win["trusted"] is True and info_a36_win["source"] == "window" and info_a36_win["y"] == 188, info_a36_win

    # Distinct UIDs across quote styles (and same UID shared across Display 0 and Display 2) still reject as conflict
    win_d0_cross_quote_conflict = (
        "  Display: mDisplayId=0 (organized) uniqueId 'local:1'\n"
        '    mBaseDisplayInfo=DisplayInfo{"Built-in", displayId 0, uniqueId="local:2"}\n'
        "    mDisplayCutout=DisplayCutout{insets=Rect(0, 128 - 0, 0)}\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    info_cross_quote_conflict = inspect_android_spaces_row_y(
        win_d0_cross_quote_conflict, 1080, 2400, density=420, display_dump=disp_uid1
    )
    assert info_cross_quote_conflict["trusted"] is False and info_cross_quote_conflict["source"] == "none", info_cross_quote_conflict
    win_d0_shared_single = (
        "  Display: mDisplayId=0 (organized) uniqueId 'local:4619'\n"
        "    mDisplayCutout=DisplayCutout{insets=Rect(0, 128 - 0, 0)}\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    disp_d2_shared_double = (
        "  Display 2:\n"
        '    mBaseDisplayInfo=DisplayInfo{"External", displayId 2, uniqueId="local:4619"}\n'
    )
    info_d0_d2_shared = inspect_android_spaces_row_y(
        win_d0_shared_single, 1080, 2400, density=420, display_dump=disp_d2_shared_double
    )
    assert info_d0_d2_shared["trusted"] is False and info_d0_d2_shared["source"] == "none", info_d0_d2_shared

    # Empty or null quoted uniqueId tokens must never enter display_uids or trigger false conflicts
    for empty_or_null_token in ("uniqueId=''", 'uniqueId=""', "uniqueId='null'", 'uniqueId="null"', "uniqueId=NULL"):
        assert _parse_unique_id_tokens(empty_or_null_token) == ([], False), empty_or_null_token
    win_d0_null_tokens = (
        "  Display: mDisplayId=0 (organized)\n"
        "    uniqueId=''\n"
        '    uniqueId="null"\n'
        "    uniqueId='null'\n"
        "    uniqueId 'local:1'\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    disp_d2_null_tokens = (
        "  Display 2:\n"
        "    uniqueId=''\n"
        "    uniqueId='null'\n"
        '    uniqueId="null"\n'
    )
    info_null_tokens = inspect_android_spaces_row_y(
        win_d0_null_tokens, 1080, 2400, density=420, display_dump=disp_d2_null_tokens + disp_uid1
    )
    assert info_null_tokens["trusted"] is True and info_null_tokens["source"] == "display" and info_null_tokens["y"] == 188, info_null_tokens

    # Multi-candidate default INTERNAL displays where any candidate has null/empty/omitted UID must reject as ambiguous
    for unid_clause in ("uniqueId='null', ", "uniqueId='', ", ""):
        disp_unid_210 = (
            f'  DisplayDeviceInfo{{"Unidentified Panel": {unid_clause}1080 x 2400, density 420, '
            "cutout DisplayCutout{insets=Rect(0, 210 - 0, 0)}, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n"
        )
        info_multi_unid = inspect_android_spaces_row_y(
            win_d0_no_uid, 1080, 2400, density=420, display_dump=disp_uid1 + disp_unid_210
        )
        assert info_multi_unid["trusted"] is False and info_multi_unid["source"] == "none" and info_multi_unid["y"] != 270, info_multi_unid

    # Malformed quoted uniqueId values must never truncate to a prefix or silently pass as absent
    for bad_uid_clause in ("uniqueId='local:1,9'", "uniqueId='local:1\"", "uniqueId=\"'local:1'\""):
        assert _parse_unique_id_tokens(f"  {bad_uid_clause}") == ([], True), bad_uid_clause
        win_d0_bad_uid = (
            f"  Display: mDisplayId=0 (organized) {bad_uid_clause}\n"
            "    mDisplayCutout=DisplayCutout{insets=Rect(0, 128 - 0, 0)}\n"
            "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
        )
        info_d0_bad = inspect_android_spaces_row_y(win_d0_bad_uid, 1080, 2400, density=420, display_dump=disp_uid1)
        assert info_d0_bad["trusted"] is False and info_d0_bad["source"] == "none", info_d0_bad
        disp_d2_bad_uid = (
            "  Display 2:\n"
            f"    mBaseDisplayInfo=DisplayInfo{{\"External\", displayId 2, {bad_uid_clause}}}\n"
        )
        info_d2_bad = inspect_android_spaces_row_y(win_d0_clean_cutout, 1080, 2400, density=420, display_dump=disp_d2_bad_uid)
        assert info_d2_bad["trusted"] is False and info_d2_bad["source"] == "none", info_d2_bad
        disp_dev_bad_uid = (
            f'  DisplayDeviceInfo{{"Built-in Screen": {bad_uid_clause}, 1080 x 2400, density 420, '
            "cutout DisplayCutout{insets=Rect(0, 128 - 0, 0)}, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n"
        )
        info_dev_bad = inspect_android_spaces_row_y(win_d0_no_uid, 1080, 2400, density=420, display_dump=disp_dev_bad_uid)
        assert info_dev_bad["trusted"] is False and info_dev_bad["source"] == "none", info_dev_bad
        # Valid window cutout on Display 0 must still reject when an active INTERNAL DisplayDeviceInfo has malformed UID
        win_d0_no_uid_cutout128 = (
            win_d0_no_uid + "    mDisplayCutout=DisplayCutout{insets=Rect(0, 128 - 0, 0)}\n"
        )
        info_win_cutout_dev_bad = inspect_android_spaces_row_y(
            win_d0_no_uid_cutout128, 1080, 2400, density=420, display_dump=disp_dev_bad_uid
        )
        assert info_win_cutout_dev_bad["trusted"] is False and info_win_cutout_dev_bad["source"] == "none", info_win_cutout_dev_bad
    # Valid window cutout 128 with valid mixed-quote active INTERNAL DisplayDeviceInfo (and inactive/external/virtual noise) still prefers window 188
    win_d0_no_uid_cutout128 = (
        win_d0_no_uid + "    mDisplayCutout=DisplayCutout{insets=Rect(0, 128 - 0, 0)}\n"
    )
    disp_valid_plus_noise = (
        disp_a36_mixed_uid
        + "  DisplayDeviceInfo{\"Ext\": uniqueId='local:1,9', type EXTERNAL, state ON}\n"
        + "  DisplayDeviceInfo{\"Virt\": uniqueId='local:1,9', type VIRTUAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n"
        + "  DisplayDeviceInfo{\"Off\": uniqueId='local:1,9', type INTERNAL, state OFF, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n"
    )
    info_win_cutout_valid = inspect_android_spaces_row_y(
        win_d0_no_uid_cutout128, 1080, 2400, density=420, display_dump=disp_valid_plus_noise
    )
    assert info_win_cutout_valid["trusted"] is True and info_win_cutout_valid["source"] == "window" and info_win_cutout_valid["y"] == 188, info_win_cutout_valid

    # R4 P2-1: Landscape sideHint=LEFT displayCutout [0,0][128,1080] must be skipped (legal 123);
    # corrupt sideHint=TOP and truncated DisplayCutout{insets=Rect(0, 0 -  must fail untrusted
    win_land_left = (
        "  Display: mDisplayId=0 (organized)\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][2400,63] visible=true sideHint=TOP\n"
        "    InsetsSource id=7 type=displayCutout frame=[0,0][128,1080] visible=true sideHint=LEFT\n"
    )
    info_land_left = inspect_android_spaces_row_y(win_land_left, 2400, 1080, density=420, display_dump=primary_null_disp)
    assert info_land_left["trusted"] is True and info_land_left["source"] == "window" and info_land_left["y"] == 123, info_land_left
    win_corrupt_top_src = (
        "  Display: mDisplayId=0 (organized)\n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true sideHint=TOP\n"
        "    InsetsSource id=7 type=displayCutout frame=[0,0][1080,xx] visible=true sideHint=TOP\n"
    )
    info_corrupt_top = inspect_android_spaces_row_y(win_corrupt_top_src, 1080, 2400, density=420, display_dump=primary_null_disp)
    assert info_corrupt_top["trusted"] is False and info_corrupt_top["source"] == "none", info_corrupt_top
    win_trunc_cutout = (
        "  Display: mDisplayId=0 (organized)\n"
        "    mDisplayCutout=DisplayCutout{insets=Rect(0, 0 - \n"
        "    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    )
    info_trunc_cutout = inspect_android_spaces_row_y(win_trunc_cutout, 1080, 2400, density=420, display_dump=primary_null_disp)
    assert info_trunc_cutout["trusted"] is False and info_trunc_cutout["source"] == "none", info_trunc_cutout

    # Malformed or out-of-range declared cutout must fail untrusted (never silently return 123);
    # legitimate null/NO_CUTOUT/omitted cutout on primary INTERNAL must return 123.
    win_bar63 = "InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n"
    for bad_cutout_disp in (
        '  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:1", 1080 x 2400, cutout DisplayCutout{insets=Rect(0, xx - 0, 0)}, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n',
        '  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:1", 1080 x 2400, cutout DisplayCutout{insets=Rect(0, 1400 - 0, 0)}, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n',
    ):
        info_bad_cutout = inspect_android_spaces_row_y(win_bar63, 1080, 2400, density=420, display_dump=bad_cutout_disp)
        assert info_bad_cutout["trusted"] is False and info_bad_cutout["source"] == "none", info_bad_cutout
    for ok_notchless_disp in (
        '  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:1", 1080 x 2400, cutout null, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n',
        '  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:1", 1080 x 2400, DisplayCutout=null, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n',
        '  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:1", 1080 x 2400, cutout NO_CUTOUT, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n',
        '  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:1", 1080 x 2400, density 420, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}\n',
    ):
        info_ok_notchless = inspect_android_spaces_row_y(win_bar63, 1080, 2400, density=420, display_dump=ok_notchless_disp)
        assert info_ok_notchless["trusted"] is True and info_ok_notchless["source"] == "window" and info_ok_notchless["y"] == 123, info_ok_notchless

    info_ext_only = inspect_android_spaces_row_y("", 1080, 2400, density=420, display_dump=ext_disp_only)
    assert info_ext_only["trusted"] is False and info_ext_only["source"] == "none", info_ext_only
    info_ext_plus_int = inspect_android_spaces_row_y("", 1080, 2400, density=420, display_dump=ext_disp_only + real_p6_disp)
    assert info_ext_plus_int["trusted"] is True and info_ext_plus_int["source"] == "display" and info_ext_plus_int["y"] == 188, info_ext_plus_int

    def _write_test_png(path, w_px, h_px, bg_rgb, rects=(), rgba=False, alpha=255):
        bpp = 4 if rgba else 3
        raw_rows = []
        for y_i in range(h_px):
            row = bytearray(1 + w_px * bpp)
            row[0] = 0
            for x_i in range(w_px):
                rgb = bg_rgb
                for (cx0, cy0, cx1, cy1, crgb) in rects:
                    if cx0 <= x_i < cx1 and cy0 <= y_i < cy1:
                        rgb = crgb
                        break
                off = 1 + x_i * bpp
                row[off], row[off + 1], row[off + 2] = rgb
                if rgba:
                    row[off + 3] = alpha
            raw_rows.append(bytes(row))
        def _chunk(ctype, payload):
            crc = zlib.crc32(ctype + payload) & 0xFFFFFFFF
            return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)
        ihdr = struct.pack(">IIBBBBB", w_px, h_px, 8, 6 if rgba else 2, 0, 0, 0)
        idat = zlib.compress(b"".join(raw_rows), 1)
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", idat) + _chunk(b"IEND", b""))

    def _mk_win_dump(focus_line, win_blocks, disp_hdr="Display: mDisplayId=0 (organized)", extra_lines=""):
        return f"WINDOW MANAGER DISPLAY CONTENTS\n  {disp_hdr}\n    {focus_line}\n{extra_lines}WINDOW MANAGER WINDOWS\n{win_blocks}\n"

    with tempfile.TemporaryDirectory() as incog_td:
        work_png = os.path.join(incog_td, "work.png")
        incog_png = os.path.join(incog_td, "incog.png")
        black_secure_png = os.path.join(incog_td, "black-secure.png")
        design_png = os.path.join(incog_td, "design.png")
        dark_work_png = os.path.join(incog_td, "dark-work.png")
        dark_work_halved_png = os.path.join(incog_td, "dark-work-halved.png")
        trans_rgba_png = os.path.join(incog_td, "trans-rgba.png")
        bad_crc_png = os.path.join(incog_td, "bad-crc.png")
        no_iend_png = os.path.join(incog_td, "no-iend.png")
        work_pills = ((4, 8, 22, 16, (75, 107, 255)), (26, 8, 44, 16, (18, 165, 148)))
        incog_pills = ((36, 8, 60, 16, (166, 172, 194)),)
        work_cards = ((8, 30, 56, 70, (13, 71, 161)), (8, 74, 56, 108, (27, 94, 32)))
        work_pills_half = tuple((x0, y0, x1, y1, (r // 2, g // 2, b // 2)) for (x0, y0, x1, y1, (r, g, b)) in work_pills)
        work_cards_half = tuple((x0, y0, x1, y1, (r // 2, g // 2, b // 2)) for (x0, y0, x1, y1, (r, g, b)) in work_cards)
        _write_test_png(work_png, 64, 128, (246, 247, 252), rects=work_pills + work_cards)
        _write_test_png(incog_png, 64, 128, (18, 19, 24), rects=incog_pills)
        _write_test_png(black_secure_png, 64, 128, (0, 0, 0), rgba=True, alpha=255)
        _write_test_png(design_png, 64, 128, (244, 251, 249), rects=incog_pills)
        _write_test_png(dark_work_png, 64, 128, (14, 17, 26), rects=work_pills + work_cards)
        _write_test_png(dark_work_halved_png, 64, 128, (7, 8, 13), rects=work_pills_half + work_cards_half)
        _write_test_png(trans_rgba_png, 64, 128, (0, 0, 0), rgba=True, alpha=0)
        with open(incog_png, "rb") as f:
            raw_png = bytearray(f.read())
        with open(no_iend_png, "wb") as f:
            f.write(raw_png[:-12])
        raw_png[-1] ^= 0xFF
        with open(bad_crc_png, "wb") as f:
            f.write(raw_png)

        st_work = os.path.join(incog_td, "work.json")
        st_design = os.path.join(incog_td, "design.json")
        st_empty = os.path.join(incog_td, "empty.json")
        st_blank_id = os.path.join(incog_td, "blank-id.json")
        st_corrupt = os.path.join(incog_td, "corrupt.json")
        st_missing = os.path.join(incog_td, "missing.json")
        v1_base = {"version": 1, "spaces": [{"id": "space-work", "title": "Work"}], "tab_snapshot": {"tabs": []}}
        with open(st_work, "w", encoding="utf-8") as f:
            json.dump({**v1_base, "active_space_id": "space-work"}, f)
        with open(st_design, "w", encoding="utf-8") as f:
            json.dump({**v1_base, "active_space_id": "space-design"}, f)
        with open(st_empty, "w", encoding="utf-8") as f:
            json.dump({}, f)
        with open(st_blank_id, "w", encoding="utf-8") as f:
            json.dump({**v1_base, "active_space_id": "   "}, f)
        with open(st_corrupt, "w", encoding="utf-8") as f:
            f.write("{corrupt-json")

        before_plain_dump = _mk_win_dump(
            "mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}",
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mDisplayId=0 package=surf.afk.zan\n"
            "    mAttrs={(0,0)(fillxfill) ty=BASE_APPLICATION fl=LAYOUT_IN_SCREEN SPLIT_TOUCH HARDWARE_ACCELERATED pfl=NO_MOVE_ANIMATION}\n",
        )
        after_sec_sym_dump = _mk_win_dump(
            "mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}",
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mDisplayId=0 package=surf.afk.zan\n"
            "    mAttrs={(0,0)(fillxfill) ty=BASE_APPLICATION fl=LAYOUT_IN_SCREEN SECURE HARDWARE_ACCELERATED pfl=NO_MOVE_ANIMATION}\n",
        )
        after_sec_hex_dump = (
            "WINDOW MANAGER WINDOWS (dumpsys window windows)\n"
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mDisplayId=0 package=surf.afk.zan\n"
            "    mAttrs={(0,0)(fillxfill) ty=BASE_APPLICATION fl=0x81812100 pfl=0x16020040}\n"
            "  mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}\n"
        )
        after_shade_conflict = _mk_win_dump(
            "mCurrentFocus=Window{shade1 u0 com.android.systemui/NotificationShade}",
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mDisplayId=0 mAttrs={(0,0)(fillxfill) fl=LAYOUT_IN_SCREEN SECURE}\n",
            extra_lines="    mFocusedApp=ActivityRecord{r1 u0 surf.afk.zan/dev.invar.MainActivity t1}\n",
        )
        after_null_focus = _mk_win_dump(
            "mCurrentFocus=null",
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mDisplayId=0 mAttrs={(0,0)(fillxfill) fl=LAYOUT_IN_SCREEN SECURE}\n",
            extra_lines="    mFocusedApp=ActivityRecord{r1 u0 surf.afk.zan/dev.invar.MainActivity t1}\n",
        )
        after_disp1_only = _mk_win_dump(
            "mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}",
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mDisplayId=1 mAttrs={(0,0)(fillxfill) fl=LAYOUT_IN_SCREEN SECURE}\n",
            disp_hdr="Display: mDisplayId=1 (organized)",
        )
        after_beta_pkg = _mk_win_dump(
            "mCurrentFocus=Window{abc1234 u0 surf.afk.zan.beta/dev.invar.MainActivity}",
            "  Window #4 Window{abc1234 u0 surf.afk.zan.beta/dev.invar.MainActivity}:\n"
            "    mDisplayId=0 mAttrs={(0,0)(fillxfill) fl=LAYOUT_IN_SCREEN SECURE}\n",
        )
        # R4 P2-2: no display ID anywhere -> reject; InsetsSource flags=0x2000 -> NOT FLAG_SECURE; multiline mAttrs fl= -> accept
        no_disp_id_before = (
            "WINDOW MANAGER WINDOWS\n"
            "  mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}\n"
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mAttrs={(0,0)(fillxfill) fl=LAYOUT_IN_SCREEN}\n"
        )
        no_disp_id_after = (
            "WINDOW MANAGER WINDOWS\n"
            "  mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}\n"
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mAttrs={(0,0)(fillxfill) fl=LAYOUT_IN_SCREEN SECURE}\n"
        )
        after_insets_0x2000 = _mk_win_dump(
            "mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}",
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mDisplayId=0 package=surf.afk.zan\n"
            "    mAttrs={(0,0)(fillxfill) ty=BASE_APPLICATION fl=LAYOUT_IN_SCREEN}\n"
            "    InsetsSource id=3 type=ime frame=[0,1520][1080,2400] visible=true flags=0x2000\n",
        )
        after_multiline_attrs_hex = _mk_win_dump(
            "mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}",
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mDisplayId=0 package=surf.afk.zan\n"
            "    mAttrs={(0,0)(fillxfill) sim={adjust=resize} ty=BASE_APPLICATION\n"
            "      fl=0x81812100\n"
            "      pfl=0x16020040}\n",
        )
        after_multiline_attrs_flags = _mk_win_dump(
            "mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}",
            "  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:\n"
            "    mDisplayId=0 package=surf.afk.zan\n"
            "    mAttrs={(0,0)(fillxfill) sim={adjust=resize} ty=BASE_APPLICATION\n"
            "      flags=[LAYOUT_IN_SCREEN SECURE]\n"
            "      pfl=NO_MOVE_ANIMATION}\n",
        )
        # RGB PNG (color_type=2) with tRNS chunk must be rejected
        rgb_trns_png = os.path.join(incog_td, "rgb-trns.png")
        with open(incog_png, "rb") as f:
            incog_bytes = f.read()
        trns_payload = struct.pack(">HHH", 0, 0, 0)
        trns_chunk = struct.pack(">I", len(trns_payload)) + b"tRNS" + trns_payload + struct.pack(">I", zlib.crc32(b"tRNS" + trns_payload) & 0xFFFFFFFF)
        # Insert tRNS right after IHDR (8-byte sig + 25-byte IHDR = 33 bytes)
        with open(rgb_trns_png, "wb") as f:
            f.write(incog_bytes[:33] + trns_chunk + incog_bytes[33:])

        # R4 P2-3: strict v1 state negative fixtures
        st_ver_float = os.path.join(incog_td, "ver-float.json")
        st_no_tabs = os.path.join(incog_td, "no-tabs.json")
        st_bad_tabs = os.path.join(incog_td, "bad-tabs.json")
        st_missing_sp = os.path.join(incog_td, "missing-sp.json")
        st_incog_kind = os.path.join(incog_td, "incog-kind.json")
        with open(st_ver_float, "w", encoding="utf-8") as f:
            json.dump({**v1_base, "version": 1.0, "active_space_id": "space-work"}, f)
        with open(st_no_tabs, "w", encoding="utf-8") as f:
            json.dump({**v1_base, "tab_snapshot": {}, "active_space_id": "space-work"}, f)
        with open(st_bad_tabs, "w", encoding="utf-8") as f:
            json.dump({**v1_base, "tab_snapshot": {"tabs": "invalid"}, "active_space_id": "space-work"}, f)
        with open(st_missing_sp, "w", encoding="utf-8") as f:
            json.dump({**v1_base, "active_space_id": "space-missing"}, f)
        with open(st_incog_kind, "w", encoding="utf-8") as f:
            json.dump({"version": 1, "spaces": [{"id": "space-work", "kind": "incognito"}], "tab_snapshot": {"tabs": []}, "active_space_id": "space-work"}, f)

        # Reject: whole-screen RGB-halved dark Work without FLAG_SECURE transition
        ok_no_sec, msg_no_sec, _ = verify_incognito_switch(
            dark_work_png, dark_work_halved_png, st_work, st_work, spaces_row_y_px=12,
            before_focus_dump=before_plain_dump, after_focus_dump=before_plain_dump,
        )
        assert not ok_no_sec and "FLAG_SECURE" in msg_no_sec, (ok_no_sec, msg_no_sec)
        # Reject: missing Display #0 ownership on both focus & window, and InsetsSource flags=0x2000 spoof
        ok_nodisp, msg_nodisp, _ = verify_incognito_switch(
            work_png, incog_png, st_work, st_work, spaces_row_y_px=12,
            before_focus_dump=no_disp_id_before, after_focus_dump=no_disp_id_after,
        )
        assert not ok_nodisp and "Display #0" in msg_nodisp, (ok_nodisp, msg_nodisp)
        ok_ins_sec, msg_ins_sec, _ = verify_incognito_switch(
            work_png, incog_png, st_work, st_work, spaces_row_y_px=12,
            before_focus_dump=before_plain_dump, after_focus_dump=after_insets_0x2000,
        )
        assert not ok_ins_sec and "FLAG_SECURE" in msg_ins_sec, (ok_ins_sec, msg_ins_sec)
        # Reject: SystemUI NotificationShade conflict, mCurrentFocus=null, Display #1-only, surf.afk.zan.beta
        for tag, bad_after in (
            ("shade", after_shade_conflict),
            ("null", after_null_focus),
            ("disp1", after_disp1_only),
            ("beta", after_beta_pkg),
        ):
            ok_fg, msg_fg, _ = verify_incognito_switch(
                work_png, incog_png, st_work, st_work, spaces_row_y_px=12,
                before_focus_dump=before_plain_dump, after_focus_dump=bad_after,
            )
            assert not ok_fg, f"{tag} unexpectedly passed: {msg_fg}"
        # Reject: regular space switch, {} state, whitespace-only active_space_id, corrupt/missing, float version, bad tab_snapshot/tabs, missing/incognito space
        for tag, bs, as_ in (
            ("design", st_work, st_design),
            ("empty-after", st_work, st_empty),
            ("empty-both", st_empty, st_empty),
            ("blank-id", st_blank_id, st_blank_id),
            ("corrupt", st_corrupt, st_work),
            ("missing", st_missing, st_work),
            ("ver-float", st_ver_float, st_ver_float),
            ("no-tabs", st_no_tabs, st_no_tabs),
            ("bad-tabs", st_bad_tabs, st_bad_tabs),
            ("missing-sp", st_missing_sp, st_missing_sp),
            ("incog-kind", st_incog_kind, st_incog_kind),
        ):
            ok_st, msg_st, _ = verify_incognito_switch(
                work_png, incog_png, bs, as_, spaces_row_y_px=12,
                before_focus_dump=before_plain_dump, after_focus_dump=after_sec_sym_dump,
            )
            assert not ok_st, f"state case {tag} unexpectedly passed: {msg_st}"
        # Reject: PNG integrity, transparent RGBA, and RGB tRNS chunk even when FLAG_SECURE transitioned
        for tag, bad_png, expect_sub in (
            ("no-iend", no_iend_png, "IEND"),
            ("bad-crc", bad_crc_png, "CRC"),
            ("trans-rgba", trans_rgba_png, "transparent RGBA"),
            ("rgb-trns", rgb_trns_png, "tRNS"),
        ):
            ok_p, msg_p, _ = verify_incognito_switch(
                work_png, bad_png, st_work, st_work, spaces_row_y_px=12,
                before_focus_dump=before_plain_dump, after_focus_dump=after_sec_sym_dump,
            )
            assert not ok_p and expect_sub in msg_p, (tag, ok_p, msg_p)
        # Accept: non-SECURE -> SECURE (symbolic, hex 0x2000, multiline mAttrs fl=/flags=[...]) with visible Incognito PNG AND all-black FLAG_SECURE PNG
        for tag, b_png, a_png, a_dump in (
            ("light-work->incog-sym", work_png, incog_png, after_sec_sym_dump),
            ("dark-work->incog-hex", dark_work_png, incog_png, after_sec_hex_dump),
            ("work->black-secure-frame", work_png, black_secure_png, after_sec_sym_dump),
            ("work->multiline-attrs-hex", work_png, incog_png, after_multiline_attrs_hex),
            ("work->multiline-attrs-flags", work_png, black_secure_png, after_multiline_attrs_flags),
        ):
            ok_pass, msg_pass, _ = verify_incognito_switch(
                b_png, a_png, st_work, st_work, spaces_row_y_px=12,
                before_focus_dump=before_plain_dump, after_focus_dump=a_dump,
            )
            assert ok_pass, f"{tag} failed: {msg_pass}"
    print("[self-test] PASS incognito-switch-verify: rejected no-FLAG_SECURE/shade/null/disp1/beta/{}/blank-id/corrupt/missing/bad-PNG; accepted false->true FLAG_SECURE (sym+hex) with visible & all-black frames")
    print("[self-test] PASS spaces-row-y: ios 667/20, 736/20, 852/59, 874/62; android 800dp/52, 800dp/24, 2400px/136 & cutout 128->188 at 420dpi, hidden/display-1 filtered")
    print("[self-test] PASS android-ime (density): 1080x2400@2.5x ime->865 closed->1745; 375x667 closed->405 ime->145; 393x852 closed->590")

    # One line through a keyboard as it grows on 1080x2400 at 2.5x: 262pt over it while the 302pt panel has room, then
    # 40pt under the search's head (a 24pt status bar, or the dump's own), with no leap between neighbours.
    def at_25(top, bar=""):
        return compute_android_search_field_y(bar + f"InsetsSource id=3 type=ime frame=[0,{top}][1080,2400] visible=true", w, h, density=400)[0]

    assert (at_25(1520), at_25(1020), at_25(1000)) == (865, 365, 345), (at_25(1520), at_25(1020), at_25(1000))
    assert all(0 <= at_25(t) - at_25(t - 1) <= 1 for t in range(841, 1521)), "search_y leaps between neighbouring keyboard tops"
    assert (at_25(946), at_25(945), at_25(900), at_25(840)) == (291, 290, 290, 290), (at_25(946), at_25(945), at_25(900))
    tall_bar = "InsetsSource id=1 type=statusBars frame=[0,0][1080,136] visible=true\n"
    assert (at_25(1020, tall_bar), at_25(1000, tall_bar), at_25(900, tall_bar)) == (366, 366, 366), at_25(900, tall_bar)
    off_bar = "Display #1 (init=1080x2400):\n  InsetsSource id=1 type=statusBars frame=[0,0][1080,300] visible=true\nDisplay #0 (init=1080x2400):\n  "
    assert at_25(900, off_bar) == 290, at_25(900, off_bar)
    print("[self-test] PASS android-ime (continuous): 1080x2400@2.5x top=1520->865, 1020->365, 1000->345, 900->290 (136px status bar->366), step <=1px per px")

    # Unbraced & braced InsetsSource visible=false must fall back even with stale InputMethod window + mInputShown=false
    for tag, dump, im_dump in (
        (
            "insets-unbraced-hidden-stale-window",
            "InsetsSource id=3 type=ime frame=[0,1520][1080,2400] visible=false flags= sideHint=BOTTOM boundingRects=null\n"
            "  Window #3 Window{abc u0 InputMethod}:\n"
            "    mHasSurface=true isOnScreen=true mFrame=[0,1520][1080,2400]\n",
            "mInputShown=false",
        ),
        (
            "insets-braced-hidden-stale-window",
            "InsetsSource: {id=3, type=ime, frame=[0,1520][1080,2400], visible=false}\n"
            "  Window #3 Window{abc u0 InputMethod}:\n"
            "    mHasSurface=true isOnScreen=true mFrame=[0,1520][1080,2400]\n",
            "",
        ),
    ):
        y, top = compute_android_search_field_y(dump, w, h, input_method_dump=im_dump)
        assert top is None and y == default_y, f"{tag}: got y={y}, top={top}"
        print(f"[self-test] PASS android-ime ({tag}): fallback search_y={y}")

    # Window{... InputMethod} visible vs visible=false & mInputShown=false override
    win_visible = (
        "  Window #4 Window{1234abcd u0 InputMethod}:\n"
        "    mDisplayId=0 mHasSurface=true isOnScreen=true\n"
        "    mViewVisibility=0x0 mFrame=[0,1560][1080,2400]\n"
    )
    y, top = compute_android_search_field_y(win_visible, w, h)
    assert top == 1560 and y == 873, f"window-visible: got y={y}, top={top}"
    print(f"[self-test] PASS android-ime (window-visible): ime_top={top} -> search_y={y}")

    y_stale, top_stale = compute_android_search_field_y(win_visible, w, h, input_method_dump="mInputShown=false")
    assert top_stale is None and y_stale == default_y, (y_stale, top_stale)
    print(f"[self-test] PASS android-ime (stale-window-input-shown-false): fallback search_y={y_stale}")

    win_insets_fallback = (
        "  Window #4 Window{1234abcd u0 InputMethod}:\n"
        "    mHasSurface=true mViewVisibility=0x0\n"
        "    mFrame=[0,0][1080,2400]\n"
        "    mGivenContentInsets=[0,1540][0,0]\n"
    )
    y, top = compute_android_search_field_y(win_insets_fallback, w, h)
    assert top == 1540 and y == 853, f"window-given-insets: got y={y}, top={top}"
    print(f"[self-test] PASS android-ime (window-given-insets): ime_top={top} -> search_y={y}")

    # Display filtering (Display #1 ignored) & width/bottom bounds validation
    multi_display = (
        "Display #1 (init=1080x2400):\n"
        "  InsetsSource id=3 type=ime frame=[0,1400][1080,2400] visible=true\n"
        "Display #0 (init=1080x2400):\n"
        "  InsetsSource id=3 type=ime frame=[0,1520][1080,2400] visible=true\n"
    )
    y_d0, top_d0 = compute_android_search_field_y(multi_display, w, h)
    assert top_d0 == 1520 and y_d0 == 833, (y_d0, top_d0)
    print(f"[self-test] PASS android-ime (display-0-filter): ignored Display #1, picked Display #0 ime_top={top_d0}")

    only_disp1 = (
        "Display #1 (init=1080x2400):\n"
        "  InsetsSource id=3 type=ime frame=[0,1400][1080,2400] visible=true\n"
    )
    y_d1, top_d1 = compute_android_search_field_y(only_disp1, w, h)
    assert top_d1 is None and y_d1 == default_y, (y_d1, top_d1)
    print(f"[self-test] PASS android-ime (display-1-only-ignored): fallback search_y={y_d1}")

    # AOSP Android 16 DisplayContent.dump() header: "Display: mDisplayId=N"
    aosp16_d0_hidden = (
        "  Display: mDisplayId=1\n"
        "    InsetsSource id=3 type=ime frame=[0,1400][1080,2400] visible=true\n"
        "  Display: mDisplayId=0\n"
        "    InsetsSource id=3 type=ime frame=[0,1520][1080,2400] visible=false\n"
    )
    y_a16_hid, top_a16_hid = compute_android_search_field_y(aosp16_d0_hidden, w, h)
    assert top_a16_hid is None and y_a16_hid == default_y, (y_a16_hid, top_a16_hid)
    aosp16_d0_vis = (
        "  Display: mDisplayId=1\n"
        "    InsetsSource id=3 type=ime frame=[0,1400][1080,2400] visible=true\n"
        "  Display: mDisplayId=0\n"
        "    InsetsSource id=3 type=ime frame=[0,1520][1080,2400] visible=true\n"
    )
    y_a16_vis, top_a16_vis = compute_android_search_field_y(aosp16_d0_vis, w, h)
    assert top_a16_vis == 1520 and y_a16_vis == 833, (y_a16_vis, top_a16_vis)
    print(f"[self-test] PASS android-ime (display-mDisplayId-header): hidden->{y_a16_hid}, visible->{y_a16_vis}")

    # Landscape 2400x1080 lowers min_top to 25% (270): top=360 accepted, top=200 rejected
    y_land, top_land = compute_android_search_field_y(
        "InsetsSource id=3 type=ime frame=[0,360][2400,1080] visible=true", 2400, 1080
    )
    assert top_land == 360 and y_land == 304, (y_land, top_land)
    y_land_hi, top_land_hi = compute_android_search_field_y(
        "InsetsSource id=3 type=ime frame=[0,200][2400,1080] visible=true", 2400, 1080
    )
    assert top_land_hi is None and y_land_hi == 1080 - 687, (y_land_hi, top_land_hi)
    print(f"[self-test] PASS android-ime (landscape-25pct-floor): 2400x1080 top=360->{y_land}, top=200->fallback {y_land_hi}")

    for tag, dump in (
        (
            "window-visible-false",
            "  Window #4 Window{1234abcd u0 InputMethod}:\n    visible=false mFrame=[0,1560][1080,2400]\n",
        ),
        (
            "window-offscreen",
            "  Window #4 Window{1234abcd u0 InputMethod}:\n    isOnScreen=false mHasSurface=true mFrame=[0,1560][1080,2400]\n",
        ),
        ("empty-dump", ""),
        (
            "extreme-too-high",
            "InsetsSource: {type=ime frame=[0,200][1080,2400] visible=true}",
        ),
        (
            "extreme-too-low",
            "InsetsSource: {type=ime frame=[0,2200][1080,2400] visible=true}",
        ),
        (
            "extreme-inverted",
            "InsetsSource: {type=ime frame=[0,1600][1080,1500] visible=true}",
        ),
        (
            "extreme-zero",
            "InsetsSource: {type=ime frame=[0,0][0,0] visible=true}",
        ),
        (
            "mismatched-width",
            "InsetsSource id=3 type=ime frame=[0,1520][2200,2400] visible=true",
        ),
        (
            "mismatched-bottom",
            "InsetsSource id=3 type=ime frame=[0,900][1080,1500] visible=true",
        ),
    ):
        y, top = compute_android_search_field_y(dump, w, h)
        assert top is None and y == default_y, f"{tag}: got y={y}, top={top}"
        print(f"[self-test] PASS android-ime ({tag}): fallback search_y={y}")

    # Linear scan regression test (no catastrophic regex backtracking on unclosed braces; timing logged only)
    t0 = mono_now()
    y_bt, top_bt = compute_android_search_field_y("InsetsSource: {type=ime " * 800, w, h)
    elapsed_ms = (mono_now() - t0) * 1000.0
    assert top_bt is None and y_bt == default_y, (y_bt, top_bt)
    print(f"[self-test] PASS android-ime (no-regex-backtracking): 800 unclosed tokens -> fallback {y_bt} ({elapsed_ms:.2f}ms)")

    # Window{... InputMethod} without explicit visibility uses dumpsys input_method mInputShown
    win_ambiguous = "  Window #4 Window{999 u0 InputMethod}:\n    mFrame=[0,1500][1080,2400]\n"
    y_shown, top_shown = compute_android_search_field_y(win_ambiguous, w, h, input_method_dump="mInputShown=true")
    y_unshown, top_unshown = compute_android_search_field_y(win_ambiguous, w, h, input_method_dump="mInputShown=false")
    assert top_shown == 1500 and y_shown == 813, (y_shown, top_shown)
    assert top_unshown is None and y_unshown == default_y, (y_unshown, top_unshown)
    print(f"[self-test] PASS android-ime (input-method-cross-check): shown->{y_shown}, hidden->{y_unshown}")

    # 2. ab-summary 5x5 bidirectional PASS / boundary / FAIL / malformed rejection
    def _make_5x5(a_req, b_req, a_vis, b_vis):
        pairs = []
        for i in range(10):
            pairs.append({
                "order": "forward" if i % 2 == 0 else "reverse",
                "a": {"first_request_ms": a_req[i], "first_visible_ms": a_vis[i], "log_path": f"p{i+1}-a.log"},
                "b": {"first_request_ms": b_req[i], "first_visible_ms": b_vis[i], "log_path": f"p{i+1}-b.log"},
            })
        return {
            "platform": "android",
            "ime": "com.google.android.inputmethod.latin/.LatinIME",
            "a": {"label": "main", "sha": "a" * 40, "log_path": "a.log"},
            "b": {"label": "pr", "sha": "b" * 40, "log_path": "b.log"},
            "pairs": pairs,
        }

    # PASS (5x5, delta_median = +10.0 ms on first_request_ms, +25.0 ms on first_visible_ms)
    a_req = [400, 410, 420, 430, 440, 405, 415, 425, 435, 445]
    b_req = [x + 10 for x in a_req]
    a_vis = [600, 610, 620, 630, 640, 605, 615, 625, 635, 645]
    b_vis = [x + 25 for x in a_vis]
    rep_pass = summarize_coldstart_ab(_make_5x5(a_req, b_req, a_vis, b_vis))
    assert rep_pass["verdict"] == "PASS", rep_pass
    assert rep_pass["pair_counts"] == {"forward": 5, "reverse": 5, "total": 10}
    m_req = rep_pass["metrics"]["first_request_ms"]
    assert m_req["a_raw_ms"] == [float(x) for x in a_req]
    assert m_req["b_raw_ms"] == [float(x) for x in b_req]
    assert m_req["a"]["median_ms"] == 422.5 and m_req["b"]["median_ms"] == 432.5, m_req
    assert m_req["a"]["mean_ms"] == 422.5 and m_req["b"]["mean_ms"] == 432.5, m_req
    assert abs(m_req["a"]["sd_ms"] - 15.138) < 0.01, m_req
    assert m_req["delta_median_ms"] == 10.0 and abs(m_req["delta_median_pct"] - 2.37) < 0.02, m_req
    assert m_req["status"] == "PASS"
    table_text = format_coldstart_ab_table(rep_pass)
    assert "PASS" in table_text and "first_request_ms" in table_text and "first_visible_ms" in table_text
    assert "forward (n=5)" in table_text and "reverse (n=5)" in table_text and "combined (n=10)" in table_text
    assert m_req["directions"]["forward"]["delta_median_ms"] == 10.0
    assert m_req["directions"]["reverse"]["delta_median_ms"] == 10.0
    assert m_req["directions"]["combined"]["delta_median_ms"] == 10.0
    assert rep_pass["direction_reversal"] is False and rep_pass["alerts"] == []
    print("[self-test] PASS ab-summary (5x5-pass): median/mean/SD/pct, per-direction forward/reverse/combined, and <=50ms PASS verified")

    # Direction reversal (Simpson's paradox: forward -2000ms, reverse +4000ms, combined +100ms)
    rev_payload = {
        "platform": "android",
        "pairs": [
            {"direction": "baseline-first", "a": {"first_request_ms": 5000.0}, "b": {"first_request_ms": 2900.0}},
            {"direction": "baseline-first", "a": {"first_request_ms": 5000.0}, "b": {"first_request_ms": 3000.0}},
            {"direction": "baseline-first", "a": {"first_request_ms": 5000.0}, "b": {"first_request_ms": 4200.0}},
            {"direction": "candidate-first", "a": {"first_request_ms": 5000.0}, "b": {"first_request_ms": 6000.0}},
            {"direction": "candidate-first", "a": {"first_request_ms": 5000.0}, "b": {"first_request_ms": 9000.0}},
            {"direction": "candidate-first", "a": {"first_request_ms": 5000.0}, "b": {"first_request_ms": 9100.0}},
        ],
    }
    rep_rev = summarize_coldstart_ab(rev_payload)
    m_rev = rep_rev["metrics"]["first_request_ms"]
    assert rep_rev["verdict"] == "FAIL" and rep_rev["direction_reversal"] is True, rep_rev
    assert "DIRECTION_REVERSAL" in m_rev["alerts"], m_rev
    assert m_rev["directions"]["forward"]["delta_median_ms"] == -2000.0, m_rev
    assert m_rev["directions"]["reverse"]["delta_median_ms"] == 4000.0, m_rev
    assert m_rev["directions"]["combined"]["delta_median_ms"] == 100.0, m_rev
    rev_table = format_coldstart_ab_table(rep_rev)
    assert "DIRECTION_REVERSAL" in rev_table and "forward (n=3)" in rev_table and "reverse (n=3)" in rev_table and "combined (n=6)" in rev_table
    # Even when combined (+100ms) is under a looser threshold (200ms), direction reversal still fails
    rep_rev_loose = summarize_coldstart_ab(rev_payload, threshold_ms_override=200.0)
    assert rep_rev_loose["verdict"] == "FAIL" and rep_rev_loose["direction_reversal"] is True, rep_rev_loose
    assert rep_rev_loose["metrics"]["first_request_ms"]["combined"]["status"] == "PASS"
    print("[self-test] PASS ab-summary (direction-reversal): forward=-2000ms, reverse=+4000ms, combined=+100ms flagged DIRECTION_REVERSAL and FAIL")

    # Single-direction regression masked by combined median (forward +10ms, reverse +80ms, combined +45ms <= 50ms)
    rep_one_dir = summarize_coldstart_ab(
        {
            "pairs": [
                {"phase": "forward", "a": {"first_request_ms": 400.0}, "b": {"first_request_ms": 410.0}},
                {"phase": "reverse", "a": {"first_request_ms": 400.0}, "b": {"first_request_ms": 480.0}},
            ]
        }
    )
    m_one_dir = rep_one_dir["metrics"]["first_request_ms"]
    assert rep_one_dir["verdict"] == "FAIL" and m_one_dir["combined"]["status"] == "PASS", rep_one_dir
    assert "REVERSE_REGRESSION" in m_one_dir["alerts"] and m_one_dir["directions"]["reverse"]["status"] == "FAIL", m_one_dir
    print("[self-test] PASS ab-summary (single-direction-regression): combined=+45ms PASS but reverse=+80ms flagged REVERSE_REGRESSION and FAIL")

    # Legacy undirected input (no order/direction/phase field) remains backward compatible
    rep_legacy = summarize_coldstart_ab(
        {
            "platform": "ios",
            "pairs": [
                {"a": {"first_request_ms": 400.0}, "b": {"first_request_ms": 410.0}},
                {"a": {"first_request_ms": 420.0}, "b": {"first_request_ms": 430.0}},
            ],
        }
    )
    assert rep_legacy["verdict"] == "PASS" and rep_legacy["direction_reversal"] is False, rep_legacy
    assert rep_legacy["pair_counts"]["undirected"] == 2 and "directions" not in rep_legacy["metrics"]["first_request_ms"], rep_legacy
    legacy_table = format_coldstart_ab_table(rep_legacy)
    assert "undirected" in legacy_table and "forward (n=" not in legacy_table
    print("[self-test] PASS ab-summary (legacy-undirected): no direction field handled cleanly with combined median only")

    # Boundary PASS (delta_median == 50.0 ms)
    b_req_bound = [x + 50 for x in a_req]
    rep_bound = summarize_coldstart_ab(_make_5x5(a_req, b_req_bound, a_vis, b_vis))
    assert rep_bound["verdict"] == "PASS" and rep_bound["metrics"]["first_request_ms"]["delta_median_ms"] == 50.0
    print("[self-test] PASS ab-summary (5x5-boundary-50ms): exact 50.0ms threshold PASS verified")

    # FAIL (delta_median == 51.0 ms > 50.0 ms)
    b_req_fail = [x + 51 for x in a_req]
    rep_fail = summarize_coldstart_ab(_make_5x5(a_req, b_req_fail, a_vis, b_vis))
    assert rep_fail["verdict"] == "FAIL" and rep_fail["metrics"]["first_request_ms"]["status"] == "FAIL"
    print("[self-test] PASS ab-summary (5x5-fail): >50ms regression FAIL verified")

    # Unrounded threshold comparison & small-value percentage (no premature rounding)
    rep_sub_ms_fail = summarize_coldstart_ab(
        {
            "pairs": [
                {"order": "forward", "a": {"first_request_ms": 100.0}, "b": {"first_request_ms": 150.0004}},
                {"order": "reverse", "a": {"first_request_ms": 100.0}, "b": {"first_request_ms": 150.0004}},
            ]
        }
    )
    assert rep_sub_ms_fail["verdict"] == "FAIL", rep_sub_ms_fail
    rep_tiny_pct = summarize_coldstart_ab(
        {
            "pairs": [
                {"order": "forward", "a": {"first_request_ms": 0.0004}, "b": {"first_request_ms": 0.0008}},
                {"order": "reverse", "a": {"first_request_ms": 0.0004}, "b": {"first_request_ms": 0.0008}},
            ]
        }
    )
    assert rep_tiny_pct["verdict"] == "PASS" and rep_tiny_pct["metrics"]["first_request_ms"]["delta_median_pct"] == 100.0, rep_tiny_pct
    rep_dec_50 = summarize_coldstart_ab(
        {
            "threshold_ms": 50,
            "pairs": [
                {"order": "forward", "a": {"first_request_ms": 100.3}, "b": {"first_request_ms": 150.3}},
                {"order": "reverse", "a": {"first_request_ms": 100.3}, "b": {"first_request_ms": 150.3}},
            ],
        }
    )
    assert rep_dec_50["verdict"] == "PASS", rep_dec_50
    rep_dec_03 = summarize_coldstart_ab(
        {
            "threshold_ms": 0.3,
            "pairs": [
                {"order": "forward", "a": {"first_request_ms": 0.1}, "b": {"first_request_ms": 0.4}},
                {"order": "reverse", "a": {"first_request_ms": 0.1}, "b": {"first_request_ms": 0.4}},
            ],
        }
    )
    assert rep_dec_03["verdict"] == "PASS", rep_dec_03
    print("[self-test] PASS ab-summary (unrounded-decimal-precision): 100 vs 150.0004 FAIL, 0.0004 vs 0.0008 +100.0%, 100.3->150.3 & 0.1->0.4 exact PASS verified")

    # Negative validation cases (must raise ValueError)
    bad_cases = [
        ("empty-pairs", {"pairs": []}),
        (
            "missing-reverse",
            {"pairs": [{"order": "forward", "a": {"first_request_ms": 100}, "b": {"first_request_ms": 105}}]},
        ),
        (
            "unbalanced-5F-4R",
            {
                "pairs": [
                    {"order": "forward" if i < 5 else "reverse", "a": {"first_request_ms": 100}, "b": {"first_request_ms": 105}}
                    for i in range(9)
                ]
            },
        ),
        (
            "missing-b-side",
            {
                "pairs": [
                    {"order": "forward", "a": {"first_request_ms": 100}, "b": {"first_request_ms": 105}},
                    {"order": "reverse", "a": {"first_request_ms": 100}},
                ]
            },
        ),
        (
            "partial-missing-metric",
            {
                "pairs": [
                    {"order": "forward", "a": {"first_request_ms": 100, "first_visible_ms": 200}, "b": {"first_request_ms": 105, "first_visible_ms": 205}},
                    {"order": "reverse", "a": {"first_request_ms": 100}, "b": {"first_request_ms": 105, "first_visible_ms": 205}},
                ]
            },
        ),
        (
            "bool-metric",
            {
                "pairs": [
                    {"order": "forward", "a": {"first_request_ms": True}, "b": {"first_request_ms": 105}},
                    {"order": "reverse", "a": {"first_request_ms": 100}, "b": {"first_request_ms": 105}},
                ]
            },
        ),
        (
            "mixed-directed-undirected",
            {
                "pairs": [
                    {"order": "forward", "a": {"first_request_ms": 100}, "b": {"first_request_ms": 105}},
                    {"a": {"first_request_ms": 100}, "b": {"first_request_ms": 105}},
                ]
            },
        ),
        (
            "overflow-1e308",
            {
                "pairs": [
                    {"order": "forward", "a": {"first_request_ms": 0.0}, "b": {"first_request_ms": 1e308}},
                    {"order": "reverse", "a": {"first_request_ms": 1e308}, "b": {"first_request_ms": 0.0}},
                ]
            },
        ),
    ]
    for name, payload in bad_cases:
        failed_as_expected = False
        try:
            summarize_coldstart_ab(payload)
        except ValueError as exc:
            failed_as_expected = True
            print(f"[self-test] PASS ab-summary negative ({name}): rejected -> {exc}")
        assert failed_as_expected, f"ab-summary negative case '{name}' unexpectedly succeeded"

    for bad_t in ("nan", "inf", "-1"):
        rejected = False
        try:
            build_coldstart_ab_spec(5, bad_t)
        except ValueError:
            rejected = True
        assert rejected, f"coldstart-ab-spec accepted invalid threshold {bad_t!r}"
    print("[self-test] PASS ab-summary (invalid-threshold-rejected): nan/inf/-1 rejected")

    spec = build_coldstart_ab_spec(5, 50.0)
    assert spec["total_pairs"] == 10 and len(spec["schedule"]) == 10
    assert [s["order"] for s in spec["schedule"][:4]] == ["forward", "reverse", "forward", "reverse"]
    print("[self-test] PASS ab-summary (coldstart-ab-spec): alternating 5x5 schedule verified")

    # Vision OCR transient e5rtError handling: recover from transient init failure, propagate persistent error, never recover OCR_LOAD_FAIL.
    e5rt_err = (
        'Swift/ErrorType.swift:254: Fatal error: Error raised at top level: '
        'TextRecognition.CRImageReaderError.e5rtError('
        '"e5rt_execution_stream_operation_create_precompiled_compute_operation_with_options call failed", 13)'
    )
    ok_payload = '[{"text":"Find in Page","x":0.1,"y":0.5,"w":0.3,"h":0.05}]'
    flaky_failed = [False]
    def _flaky_once(_timeout):
        if not flaky_failed[0]:
            flaky_failed[0] = True
            return 1, "", e5rt_err
        return 0, ok_payload, ""
    out1 = _run_vision_ocr_with_retry(_flaky_once, deadline=time.monotonic() + 30.0, retry_delay_s=0.0)
    assert "Find in Page" in out1, out1

    def _always_e5rt(_timeout):
        return 1, "", e5rt_err
    failed_e5rt = False
    try:
        _run_vision_ocr_with_retry(_always_e5rt, deadline=time.monotonic() + 30.0, retry_delay_s=0.0)
    except RuntimeError as exc:
        failed_e5rt = "e5rtError" in str(exc)
    assert failed_e5rt, "persistent e5rtError must fail with original error"

    load_failed = [False]
    def _load_fail_then_ok(_timeout):
        if not load_failed[0]:
            load_failed[0] = True
            return 2, "", "OCR_LOAD_FAIL\n"
        return 0, ok_payload, ""
    failed_load = False
    try:
        _run_vision_ocr_with_retry(_load_fail_then_ok, deadline=time.monotonic() + 30.0, retry_delay_s=0.0)
    except RuntimeError as exc:
        failed_load = "OCR_LOAD_FAIL" in str(exc)
    assert failed_load, "OCR_LOAD_FAIL must fail immediately without succeeding on retry"
    print("[self-test] PASS vision-ocr-retry: transient e5rtError recovery/exhaustion and immediate OCR_LOAD_FAIL failure verified")


def _extract_settings_obj(state_path):
    if not os.path.isfile(state_path) or os.path.getsize(state_path) == 0:
        return None, f"mobile_state.json missing or empty: {state_path}"
    try:
        with open(state_path, "r", encoding="utf-8", errors="replace") as sf:
            sdata = json.load(sf)
    except Exception as exc:
        return None, f"invalid mobile_state.json {state_path}: {exc}"
    if isinstance(sdata, dict):
        if any(k in sdata for k in ("tab_snapshot", "version", "spaces", "active_space_id", "startup_surface")):
            ts = sdata.get("tab_snapshot")
            if isinstance(ts, dict) and isinstance(ts.get("settings"), dict):
                return ts["settings"], None
            return None, None
        if isinstance(sdata.get("settings"), dict):
            return sdata["settings"], None
    return None, None


_VISION_OCR_TOTAL_BUDGET_S = 85.0
_VISION_OCR_COMPILE_CAP_S = 40.0
_VISION_OCR_ATTEMPT_CAP_S = 40.0
_VISION_OCR_MAX_ATTEMPTS = 3
_VISION_OCR_RETRY_DELAY_S = 0.5


def _is_vision_ocr_transient_error(stderr):
    """Return True only for macOS Vision cold-init E5RT/CRImageReader transient errors."""
    if not stderr or "OCR_LOAD_FAIL" in stderr:
        return False
    return any(
        tok in stderr
        for tok in ("e5rtError", "CRImageReaderError", "create_precompiled_compute_operation")
    )


def _run_vision_ocr_with_retry(
    run_once,
    deadline,
    per_attempt_cap_s=_VISION_OCR_ATTEMPT_CAP_S,
    max_attempts=_VISION_OCR_MAX_ATTEMPTS,
    retry_delay_s=_VISION_OCR_RETRY_DELAY_S,
    clock=time.monotonic,
    sleep_fn=time.sleep,
):
    """Execute Vision OCR with bounded retries on transient E5RT init errors under a single wall-clock deadline."""
    last_err = ""
    for attempt in range(1, max_attempts + 1):
        remaining = deadline - clock()
        if remaining <= 0.5:
            raise RuntimeError(last_err or "Vision OCR total time budget exhausted")
        attempt_timeout = min(per_attempt_cap_s, remaining)
        rc, stdout, stderr = run_once(attempt_timeout)
        if rc == 0:
            return stdout
        last_err = (stderr or "").strip() or f"exit code {rc}"
        if attempt < max_attempts and _is_vision_ocr_transient_error(stderr):
            remaining_after = deadline - clock()
            if remaining_after > retry_delay_s + 0.5:
                if retry_delay_s > 0:
                    sleep_fn(retry_delay_s)
                continue
        raise RuntimeError(last_err)
    raise RuntimeError(last_err or "Vision OCR failed")


def _vision_ocr_binary(swift_ocr, compile_timeout_s=_VISION_OCR_COMPILE_CAP_S):
    """Compile and cache the macOS Vision OCR helper once per source hash to avoid per-call Swift JIT overhead."""
    digest = hashlib.sha256(swift_ocr.encode("utf-8")).hexdigest()[:16]
    uid = os.getuid()
    cache_dir = os.path.join(tempfile.gettempdir(), f"zan-sim-smoke-ocr-{uid}")
    bin_path = os.path.join(cache_dir, f"vision-ocr-{digest}")
    swift_path = None
    tmp_bin = None
    try:
        try:
            st = os.lstat(cache_dir)
        except FileNotFoundError:
            os.makedirs(cache_dir, mode=0o700, exist_ok=True)
            st = os.lstat(cache_dir)
        if not stat.S_ISDIR(st.st_mode) or st.st_uid != uid or (stat.S_IMODE(st.st_mode) & 0o077) != 0:
            return None
        try:
            bst = os.lstat(bin_path)
            if (
                stat.S_ISREG(bst.st_mode)
                and bst.st_uid == uid
                and (stat.S_IMODE(bst.st_mode) & 0o022) == 0
                and os.access(bin_path, os.X_OK)
            ):
                return bin_path
            return None
        except FileNotFoundError:
            pass
        tmp_bin = f"{bin_path}.tmp.{os.getpid()}"
        with tempfile.NamedTemporaryFile("w", suffix=".swift", dir=cache_dir, delete=False) as tf:
            tf.write(swift_ocr)
            swift_path = tf.name
        timeout_s = max(1.0, min(_VISION_OCR_COMPILE_CAP_S, float(compile_timeout_s)))
        proc = subprocess.run(["swiftc", "-O", swift_path, "-o", tmp_bin], text=True, capture_output=True, timeout=timeout_s)
        if proc.returncode != 0 or not os.path.isfile(tmp_bin):
            return None
        os.chmod(tmp_bin, 0o700)
        os.replace(tmp_bin, bin_path)
        tmp_bin = None
        return bin_path
    except Exception:
        return None
    finally:
        for p in (swift_path, tmp_bin):
            if p:
                try:
                    os.unlink(p)
                except OSError:
                    pass


def _vision_ocr_rows(png_path):
    """Run macOS Vision OCR on png_path and return top-to-bottom horizontal rows with normalized bounds."""
    if sys.platform != "darwin":
        raise RuntimeError(f"Vision OCR unavailable on non-darwin platform ({sys.platform})")
    # .accurate fixes .fast misreads on tactile sheets (e.g. "Find in Page" -> "ind in Page"),
    # and usesCPUOnly = true avoids 14-60s+ Metal/ANE device-probe hangs on locked/headless macOS hosts.
    swift_ocr = (
        "import Foundation\nimport Vision\nimport ImageIO\n"
        "let url = URL(fileURLWithPath: CommandLine.arguments[1])\n"
        "guard let src = CGImageSourceCreateWithURL(url as CFURL, nil),\n"
        "      let cg = CGImageSourceCreateImageAtIndex(src, 0, nil) else { fputs(\"OCR_LOAD_FAIL\\n\", stderr); exit(2) }\n"
        "let req = VNRecognizeTextRequest()\n"
        "req.recognitionLevel = .accurate\n"
        "req.usesLanguageCorrection = false\n"
        "req.usesCPUOnly = true\n"
        "let handler = VNImageRequestHandler(cgImage: cg, options: [:])\n"
        "try handler.perform([req])\n"
        "var out: [[String: Any]] = []\n"
        "for obs in req.results ?? [] {\n"
        "  if let top = obs.topCandidates(1).first {\n"
        "    let b = obs.boundingBox\n"
        "    out.append([\"text\": top.string, \"x\": b.origin.x, \"y\": b.origin.y, \"w\": b.size.width, \"h\": b.size.height])\n"
        "  }\n"
        "}\n"
        "let data = try JSONSerialization.data(withJSONObject: out, options: [])\n"
        "if let s = String(data: data, encoding: .utf8) { print(s) }\n"
    )
    deadline = time.monotonic() + _VISION_OCR_TOTAL_BUDGET_S
    compile_budget = min(_VISION_OCR_COMPILE_CAP_S, max(0.0, deadline - time.monotonic() - 10.0))
    bin_path = _vision_ocr_binary(swift_ocr, compile_timeout_s=compile_budget) if compile_budget >= 5.0 else None

    def _run_once(attempt_timeout):
        if bin_path is not None:
            proc = subprocess.run([bin_path, png_path], text=True, capture_output=True, timeout=attempt_timeout)
            return proc.returncode, proc.stdout, proc.stderr
        with tempfile.NamedTemporaryFile("w", suffix=".swift", delete=False) as tf:
            tf.write(swift_ocr)
            swift_path = tf.name
        try:
            proc = subprocess.run(["swift", swift_path, png_path], text=True, capture_output=True, timeout=attempt_timeout)
            return proc.returncode, proc.stdout, proc.stderr
        finally:
            try:
                os.unlink(swift_path)
            except OSError:
                pass

    try:
        raw_stdout = _run_vision_ocr_with_retry(_run_once, deadline)
    except Exception as exc:
        raise RuntimeError(f"Vision OCR failed on {png_path}: {exc}")
    try:
        obs_list = json.loads(raw_stdout.strip() or "[]")
    except Exception as exc:
        raise RuntimeError(f"Vision OCR returned invalid JSON on {png_path}: {exc}")
    valid_obs = []
    for item in obs_list:
        txt = str(item.get("text", "")).strip()
        if not txt:
            continue
        x = float(item.get("x", 0.0))
        y = float(item.get("y", 0.0))
        w = max(0.0, float(item.get("w", 0.0)))
        h = max(0.001, float(item.get("h", 0.001)))
        valid_obs.append({"text": txt, "x": x, "y": y, "w": w, "h": h, "y_mid": y + h * 0.5, "y_max": y + h})
    valid_obs.sort(key=lambda o: (-o["y_mid"], o["x"]))
    grouped = []
    for o in valid_obs:
        placed = False
        for row in grouped:
            ref = row[0]
            overlap = min(o["y_max"], ref["y_max"]) - max(o["y"], ref["y"])
            if overlap > 0 or abs(o["y_mid"] - ref["y_mid"]) <= 0.5 * min(o["h"], ref["h"]):
                row.append(o)
                placed = True
                break
        if not placed:
            grouped.append([o])
    out_rows = []
    for row in grouped:
        row.sort(key=lambda o: o["x"])
        x_min = min(o["x"] for o in row)
        x_max = max(o["x"] + o["w"] for o in row)
        y_mid = sum(o["y_mid"] for o in row) / len(row)
        out_rows.append({
            "text": " ".join(o["text"] for o in row),
            "x_mid": (x_min + x_max) * 0.5,
            "y_mid": y_mid,
        })
    return out_rows


def _measure_page_b_green_ratio(png_path):
    """Measure Page B #0E6B3E green and white pixel ratios inside the central web viewport."""
    w, h, bpp, rows = _decode_png_rgb_rows(png_path)
    y0, y1 = int(h * 0.20), int(h * 0.78)
    x0, x1 = int(w * 0.08), int(w * 0.92)
    total = 0
    green_px = 0
    white_px = 0
    for y in range(y0, y1):
        row = rows[y]
        for x in range(x0, x1):
            i = x * bpp
            r, g, b = row[i], row[i + 1], row[i + 2]
            if bpp == 4:
                a = row[i + 3]
                r = (r * a + 255 * (255 - a)) // 255
                g = (g * a + 255 * (255 - a)) // 255
                b = (b * a + 255 * (255 - a)) // 255
            total += 1
            if r <= 45 and 75 <= g <= 145 and 35 <= b <= 95 and (g - r) >= 45 and (g - b) >= 20:
                green_px += 1
            elif r >= 240 and g >= 240 and b >= 240:
                white_px += 1
    return green_px / max(1, total), white_px / max(1, total), w, h


def _verify_spaces_screen_ocr(png_path, expected_titles):
    """Verify png_path is a non-green Spaces screen with top space pills and at least one restored tab title."""
    try:
        green_ratio, _, w, h = _measure_page_b_green_ratio(png_path)
    except Exception as exc:
        return 1, f"invalid Open To = Spaces screenshot {png_path}: {exc}", None, 0, 0
    if green_ratio >= 0.25:
        return (
            1,
            f"Open To = Spaces screenshot {png_path} still shows green Page B (green_ratio={green_ratio:.3f} >= 0.25, {w}x{h})",
            green_ratio,
            w,
            h,
        )
    try:
        ocr_rows = _vision_ocr_rows(png_path)
    except Exception as exc:
        return 1, f"Vision OCR failed for Open To = Spaces screenshot {png_path}: {exc}", green_ratio, w, h
    top_text = " ".join(r["text"] for r in ocr_rows if r["y_mid"] >= 0.78)
    body_text = " ".join(r["text"] for r in ocr_rows if r["y_mid"] < 0.85)
    body_norm = re.sub(r"\s+", " ", body_text).lower()
    pill_hits = sum(1 for pill in ("work", "design", "personal") if re.search(rf"\b{pill}\b", top_text, re.IGNORECASE))
    title_hits = [t for t in expected_titles if t and re.sub(r"\s+", " ", t).strip().lower() in body_norm]
    if pill_hits < 2 or not title_hits:
        row_texts = [r["text"] for r in ocr_rows]
        return (
            20,
            f"Spaces screen with restored tabs not yet rendered in {png_path} "
            f"(space_pills={pill_hits}/3, restored_titles={len(title_hits)}, green_ratio={green_ratio:.3f}); OCR rows={row_texts}",
            green_ratio,
            w,
            h,
        )
    return 0, "", green_ratio, w, h


cmd = sys.argv[1]
if cmd == "self-test":
    run_self_test()
    run_ime_and_ab_self_tests()
elif cmd == "android-search-y":
    screen_w = int(sys.argv[2])
    screen_h = int(sys.argv[3])
    win_dump_path = None
    im_dump_path = None
    density = None
    i = 4
    while i < len(sys.argv):
        if sys.argv[i] == "--window-dump" and i + 1 < len(sys.argv):
            win_dump_path = sys.argv[i + 1]
            i += 2
        elif sys.argv[i] == "--im-dump" and i + 1 < len(sys.argv):
            im_dump_path = sys.argv[i + 1]
            i += 2
        elif sys.argv[i] == "--density" and i + 1 < len(sys.argv):
            density = int(sys.argv[i + 1])
            i += 2
        else:
            raise SystemExit(f"ERROR: unknown android-search-y arg: {sys.argv[i]}")
    if win_dump_path and win_dump_path != "-":
        with open(win_dump_path, "r", encoding="utf-8", errors="replace") as f:
            win_text = f.read()
    else:
        win_text = sys.stdin.read()
    im_text = ""
    if im_dump_path and os.path.isfile(im_dump_path):
        with open(im_dump_path, "r", encoding="utf-8", errors="replace") as f:
            im_text = f.read()
    target_y, ime_top = compute_android_search_field_y(win_text, screen_w, screen_h, input_method_dump=im_text, density=density)
    print(f"{target_y} {ime_top if ime_top is not None else 'none'}")
elif cmd == "android-spaces-y":
    with open(sys.argv[4], "r", encoding="utf-8", errors="replace") as f:
        text = f.read()
    disp_text = None
    detail_mode = False
    extra = sys.argv[6:]
    if extra and extra[0] != "--detail":
        if extra[0] and os.path.isfile(extra[0]):
            with open(extra[0], "r", encoding="utf-8", errors="replace") as f:
                disp_text = f.read() or None
        extra = extra[1:]
    if "--detail" in extra:
        detail_mode = True
    info = inspect_android_spaces_row_y(text, int(sys.argv[2]), int(sys.argv[3]), density=int(sys.argv[5]), display_dump=disp_text)
    if detail_mode:
        ex = info["excerpt"].replace("\t", " ").replace("\n", " ")
        print(f"{info['y']}\t{info['safe_top']}\t{info['source']}\t{1 if info['trusted'] else 0}\t{1 if info['has_win_cutout'] else 0}\t{ex}")
    else:
        print(info["y"])
elif cmd == "verify-incognito-switch":
    before_png = sys.argv[2]
    after_png = sys.argv[3]
    before_state = None
    after_state = None
    row_y = None
    before_focus_path = None
    after_focus_path = None
    app_id = "surf.afk.zan"
    i = 4
    while i < len(sys.argv):
        if sys.argv[i] == "--before-state" and i + 1 < len(sys.argv):
            before_state = sys.argv[i + 1]
            i += 2
        elif sys.argv[i] == "--after-state" and i + 1 < len(sys.argv):
            after_state = sys.argv[i + 1]
            i += 2
        elif sys.argv[i] == "--spaces-row-y" and i + 1 < len(sys.argv):
            row_y = int(sys.argv[i + 1])
            i += 2
        elif sys.argv[i] == "--before-focus" and i + 1 < len(sys.argv):
            before_focus_path = sys.argv[i + 1]
            i += 2
        elif sys.argv[i] == "--after-focus" and i + 1 < len(sys.argv):
            after_focus_path = sys.argv[i + 1]
            i += 2
        elif sys.argv[i] == "--app-id" and i + 1 < len(sys.argv):
            app_id = sys.argv[i + 1]
            i += 2
        else:
            raise SystemExit(f"ERROR: unknown verify-incognito-switch arg: {sys.argv[i]}")
    before_focus_text = None
    if before_focus_path is not None:
        try:
            with open(before_focus_path, "r", encoding="utf-8", errors="replace") as f:
                before_focus_text = f.read()
        except OSError:
            before_focus_text = ""
    after_focus_text = None
    if after_focus_path is not None:
        try:
            with open(after_focus_path, "r", encoding="utf-8", errors="replace") as f:
                after_focus_text = f.read()
        except OSError:
            after_focus_text = ""
    ok, msg, _metrics = verify_incognito_switch(
        before_png,
        after_png,
        before_state_path=before_state,
        after_state_path=after_state,
        spaces_row_y_px=row_y,
        before_focus_dump=before_focus_text,
        after_focus_dump=after_focus_text,
        app_id=app_id,
    )
    if not ok:
        sys.stderr.write(
            f"FAIL [env-not-ready]: Incognito Space switch verification failed ({msg}) — "
            f"aborting before /incognito navigation (gesture/environment failure, not a product incognito leak)\n"
        )
        sys.exit(1)
    print(f"[android] incognito switch verified: {msg}")
elif cmd == "ios-spaces-y":
    print(ios_spaces_row_y(sys.argv[2]))
elif cmd == "coldstart-ab-spec":
    pairs_n = 5
    thresh = 50.0
    i = 2
    try:
        while i < len(sys.argv):
            if sys.argv[i] == "--threshold-ms" and i + 1 < len(sys.argv):
                thresh = _parse_finite_nonneg_float(sys.argv[i + 1], "--ab-threshold-ms")
                i += 2
            elif sys.argv[i].isdigit():
                pairs_n = int(sys.argv[i])
                i += 1
            else:
                raise ValueError(f"unknown coldstart-ab-spec arg: {sys.argv[i]}")
        spec_obj = build_coldstart_ab_spec(pairs_n, thresh)
        print(json.dumps(spec_obj, indent=2, allow_nan=False))
    except Exception as exc:
        sys.stderr.write(f"FAIL: coldstart-ab-spec error: {exc}\n")
        sys.exit(1)
elif cmd == "ab-summary":
    if len(sys.argv) < 3:
        raise SystemExit("ERROR: ab-summary requires <raw-json|->")
    src_path = sys.argv[2]
    thresh_override = None
    out_fmt = "both"
    json_out = None
    i = 3
    try:
        while i < len(sys.argv):
            if sys.argv[i] == "--threshold-ms" and i + 1 < len(sys.argv):
                thresh_override = _parse_finite_nonneg_float(sys.argv[i + 1], "--ab-threshold-ms")
                i += 2
            elif sys.argv[i] == "--format" and i + 1 < len(sys.argv):
                out_fmt = sys.argv[i + 1]
                i += 2
            elif sys.argv[i] == "--json-out" and i + 1 < len(sys.argv):
                json_out = sys.argv[i + 1]
                i += 2
            else:
                raise ValueError(f"unknown ab-summary arg: {sys.argv[i]}")
        if out_fmt not in ("both", "json", "table"):
            raise ValueError(f"invalid --ab-format '{out_fmt}' (expected both, json, or table)")
        if src_path == "-":
            raw_obj = json.load(sys.stdin)
        else:
            with open(src_path, "r", encoding="utf-8") as f:
                raw_obj = json.load(f)
        report = summarize_coldstart_ab(raw_obj, threshold_ms_override=thresh_override)
        json_blob = json.dumps(report, indent=2, allow_nan=False)
    except Exception as exc:
        sys.stderr.write(f"FAIL: ab-summary error: {exc}\n")
        sys.exit(1)
    if json_out:
        try:
            with open(json_out, "w", encoding="utf-8") as f:
                f.write(json_blob + "\n")
        except OSError as exc:
            sys.stderr.write(f"FAIL: could not write --ab-json-out '{json_out}': {exc}\n")
            sys.exit(1)
    if out_fmt == "json":
        print(json_blob)
    elif out_fmt == "table":
        print(format_coldstart_ab_table(report))
    else:
        print(format_coldstart_ab_table(report))
        print("")
        print(json_blob)
    if report["verdict"] != "PASS":
        sys.exit(1)
elif cmd == "mono-now":
    print(f"{mono_now():.6f}")
elif cmd == "serve":
    tls_cert = sys.argv[5] if len(sys.argv) > 5 and sys.argv[5] else None
    tls_key = sys.argv[6] if len(sys.argv) > 6 and sys.argv[6] else None
    serve_smoke_pages(sys.argv[2], sys.argv[3], sys.argv[4], tls_cert=tls_cert, tls_key=tls_key)
elif cmd == "check-webview":
    dumpsys_path = sys.argv[2]
    with open(dumpsys_path, "r", encoding="utf-8", errors="replace") as f:
        text = f.read()
    pkg, ver, major = parse_webview_version(text)
    if ver is None:
        sys.stderr.write("FAIL: could not parse Current WebView package from dumpsys webviewupdate\n")
        sys.exit(1)
    ok, msg = check_webview_version_str(ver)
    print(f"WEBVIEW_PACKAGE={pkg}")
    print(f"WEBVIEW_VERSION={ver}")
    print(f"WEBVIEW_MAJOR={major}")
    if not ok:
        sys.stderr.write(f"FAIL: {msg}\n")
        sys.exit(1)
elif cmd == "check-ascii-url":
    ok, msg = check_ascii_url(sys.argv[2])
    if not ok:
        sys.stderr.write(f"FAIL: {msg}\n")
        sys.exit(1)
elif cmd == "verify-request":
    ok, msg, _ = check_request_log(sys.argv[2], int(sys.argv[3]), sys.argv[4])
    if not ok:
        sys.stderr.write(f"FAIL: {msg}\n")
        sys.exit(1)
    print(f"PASS: {msg}")
elif cmd == "wait-request":
    rc, out_msg, err_msg = run_wait_request_cli(sys.argv[2:])
    if out_msg:
        print(out_msg)
    if err_msg:
        sys.stderr.write(err_msg + "\n")
    sys.exit(rc)
elif cmd == "verify-sync-off":
    # verify-sync-off <png_path> <log_path_or_empty> [--state <mobile_state.json>]
    png_path = sys.argv[2]
    log_path = sys.argv[3] if len(sys.argv) > 3 else ""
    state_path = ""
    i = 4
    while i < len(sys.argv):
        if sys.argv[i] == "--state" and i + 1 < len(sys.argv):
            state_path = sys.argv[i + 1]
            i += 2
        else:
            raise SystemExit(f"ERROR: unknown verify-sync-off arg: {sys.argv[i]}")
    if not os.path.isfile(png_path) or os.path.getsize(png_path) == 0:
        sys.stderr.write(f"FAIL: Settings Sync=Off screenshot missing or empty: {png_path}\n")
        sys.exit(1)
    try:
        _decode_png_rgb_rows(png_path, max_row=32)
    except Exception as exc:
        sys.stderr.write(f"FAIL: invalid Settings Sync=Off PNG {png_path}: {exc}\n")
        sys.exit(1)
    if state_path:
        settings_obj, st_err = _extract_settings_obj(state_path)
        if st_err:
            sys.stderr.write(f"FAIL: {st_err}\n")
            sys.exit(1)
        if not isinstance(settings_obj, dict) or settings_obj.get("sync_feature_enabled") is not False:
            got_val = settings_obj.get("sync_feature_enabled") if isinstance(settings_obj, dict) else "<missing settings>"
            sys.stderr.write(
                f"FAIL: mobile_state.json must explicitly set sync_feature_enabled=false on cold start (got {got_val!r})\n"
            )
            sys.exit(1)
    if log_path:
        if not os.path.isfile(log_path):
            sys.stderr.write(f"FAIL: cold-start log missing for Sync=Off check: {log_path}\n")
            sys.exit(1)
        with open(log_path, "r", encoding="utf-8", errors="replace") as lf:
            ltxt = lf.read()
        if not ltxt.strip():
            sys.stderr.write(f"FAIL: cold-start log is empty for Sync=Off check: {log_path}\n")
            sys.exit(1)
        for pat_name, pat_re in SYNC_LOG_FORBIDDEN_PATTERNS:
            if pat_re.search(ltxt):
                sys.stderr.write(f"FAIL: {pat_name} found in cold-start log while Sync is default-off\n")
                sys.exit(1)
    try:
        ocr_rows = _vision_ocr_rows(png_path)
    except Exception as exc:
        sys.stderr.write(f"FAIL: {exc}\n")
        sys.exit(1)
    row_texts = [r["text"] for r in ocr_rows]
    full_text = " ".join(row_texts)
    has_settings = any("settings" in rt.lower() for rt in row_texts)
    sync_off_rows = [
        rt for rt in row_texts
        if re.fullmatch(r"sync\s+off(?:\s*[>›»])?", rt.strip(), re.IGNORECASE)
    ]
    sync_on_rows = [
        rt for rt in row_texts
        if re.fullmatch(r"sync\s+on(?:\s*[>›»])?", rt.strip(), re.IGNORECASE)
    ]
    has_sync_off = (len(sync_off_rows) == 1 and len(sync_on_rows) == 0)
    has_signin = bool(re.search(r"\bsign\s*in\b", full_text, re.IGNORECASE))
    if has_signin or len(sync_on_rows) > 0:
        sys.stderr.write(
            f"FAIL: UI Sync=Off assertion failed on {png_path} "
            f"(settings={has_settings}, sync_off_rows={len(sync_off_rows)}, sync_on_rows={len(sync_on_rows)}, sign_in={has_signin}); "
            f"OCR rows={row_texts}\n"
        )
        sys.exit(1)
    if not has_settings:
        sys.stderr.write(
            f"FAIL: Settings screen not yet open on {png_path} "
            f"(settings={has_settings}, sync_off_rows={len(sync_off_rows)}, sync_on_rows={len(sync_on_rows)}, sign_in={has_signin}); "
            f"OCR rows={row_texts}\n"
        )
        sys.exit(20)
    if not has_sync_off:
        sys.stderr.write(
            f"FAIL: UI Sync=Off assertion failed on {png_path} "
            f"(settings={has_settings}, sync_off_rows={len(sync_off_rows)}, sync_on_rows={len(sync_on_rows)}, sign_in={has_signin}); "
            f"OCR rows={row_texts}\n"
        )
        sys.exit(1)
    print(f"PASS: UI Settings Sync=Off verified (ocr_rows={len(row_texts)}, sync=Off, sign_in_hidden=true)")
elif cmd == "find-ocr-tap":
    # find-ocr-tap <png_path> <screen_w> <screen_h> <target_regex> [--require-row <regex>]
    if len(sys.argv) < 6:
        raise SystemExit("ERROR: find-ocr-tap requires <png_path> <screen_w> <screen_h> <target_regex>")
    png_path = sys.argv[2]
    screen_w = float(sys.argv[3])
    screen_h = float(sys.argv[4])
    target_re = sys.argv[5]
    req_re = ""
    i = 6
    while i < len(sys.argv):
        if sys.argv[i] == "--require-row" and i + 1 < len(sys.argv):
            req_re = sys.argv[i + 1]
            i += 2
        else:
            raise SystemExit(f"ERROR: unknown find-ocr-tap arg: {sys.argv[i]}")
    if screen_w <= 0 or screen_h <= 0:
        sys.stderr.write(f"FAIL: invalid screen dimensions for find-ocr-tap: {screen_w}x{screen_h}\n")
        sys.exit(1)
    try:
        _decode_png_rgb_rows(png_path, max_row=32)
        ocr_rows = _vision_ocr_rows(png_path)
    except Exception as exc:
        sys.stderr.write(f"FAIL: find-ocr-tap failed on {png_path}: {exc}\n")
        sys.exit(1)
    row_texts = [r["text"] for r in ocr_rows]
    if req_re and not any(re.search(req_re, rt, re.IGNORECASE) for rt in row_texts):
        sys.stderr.write(f"FAIL: expected screen marker /{req_re}/ not yet visible in {png_path}; OCR rows={row_texts}\n")
        sys.exit(20)
    matches = [r for r in ocr_rows if re.search(target_re, r["text"], re.IGNORECASE)]
    if len(matches) == 0:
        sys.stderr.write(f"FAIL: target row /{target_re}/ not found in {png_path}; OCR rows={row_texts}\n")
        sys.exit(20)
    if len(matches) > 1:
        sys.stderr.write(f"FAIL: ambiguous target row /{target_re}/ ({len(matches)} matches) in {png_path}; OCR rows={row_texts}\n")
        sys.exit(1)
    hit = matches[0]
    tx = min(int(screen_w) - 1, max(0, int(round(hit["x_mid"] * screen_w))))
    ty = min(int(screen_h) - 1, max(0, int(round((1.0 - hit["y_mid"]) * screen_h))))
    print(f"{tx} {ty}")
elif cmd == "find-open-to-spaces-tap":
    # find-open-to-spaces-tap <png_path> <screen_w> <screen_h>
    if len(sys.argv) < 5:
        raise SystemExit("ERROR: find-open-to-spaces-tap requires <png_path> <screen_w> <screen_h>")
    png_path = sys.argv[2]
    screen_w = float(sys.argv[3])
    screen_h = float(sys.argv[4])
    if screen_w <= 0 or screen_h <= 0:
        sys.stderr.write(f"FAIL: invalid screen dimensions for find-open-to-spaces-tap: {screen_w}x{screen_h}\n")
        sys.exit(1)
    try:
        _decode_png_rgb_rows(png_path, max_row=32)
        ocr_rows = _vision_ocr_rows(png_path)
    except Exception as exc:
        sys.stderr.write(f"FAIL: find-open-to-spaces-tap failed on {png_path}: {exc}\n")
        sys.exit(1)
    row_texts = [r["text"] for r in ocr_rows]
    headers = [r for r in ocr_rows if re.fullmatch(r"(?:[‹<]\s*)?open\s+to", r["text"].strip(), re.IGNORECASE)]
    last_rows = [r for r in ocr_rows if re.fullmatch(r"(?:[✓✔•○◯]\s*)?last\s+page(?:\s*[✓✔])?", r["text"].strip(), re.IGNORECASE)]
    spaces_rows = [r for r in ocr_rows if re.fullmatch(r"(?:[✓✔•○◯]\s*)?spaces(?:\s*[✓✔])?", r["text"].strip(), re.IGNORECASE)]
    if len(last_rows) > 1 or len(spaces_rows) > 1:
        sys.stderr.write(
            f"FAIL: ambiguous Open To option rows in {png_path} "
            f"(last_page={len(last_rows)}, spaces={len(spaces_rows)}); OCR rows={row_texts}\n"
        )
        sys.exit(1)
    if not headers or len(last_rows) != 1 or len(spaces_rows) != 1:
        sys.stderr.write(
            f"FAIL: Open To subpage structure not yet settled in {png_path} "
            f"(headers={len(headers)}, last_page={len(last_rows)}, spaces={len(spaces_rows)}); OCR rows={row_texts}\n"
        )
        sys.exit(20)
    hdr = max(headers, key=lambda r: r["y_mid"])
    lp, sp = last_rows[0], spaces_rows[0]
    if not (hdr["y_mid"] > lp["y_mid"] > sp["y_mid"]):
        sys.stderr.write(
            f"FAIL: Open To subpage row vertical order invalid in {png_path} "
            f"(header_y={hdr['y_mid']:.3f}, last_page_y={lp['y_mid']:.3f}, spaces_y={sp['y_mid']:.3f}); OCR rows={row_texts}\n"
        )
        sys.exit(20)
    tx = min(int(screen_w) - 1, max(0, int(round(sp["x_mid"] * screen_w))))
    ty = min(int(screen_h) - 1, max(0, int(round((1.0 - sp["y_mid"]) * screen_h))))
    print(f"{tx} {ty}")
elif cmd == "sleep-until-elapsed":
    # sleep-until-elapsed <start_mono> <min_seconds>
    rem = float(sys.argv[3]) - (mono_now() - float(sys.argv[2]))
    if rem > 0:
        time.sleep(rem)
elif cmd == "verify-open-to-spaces-screen":
    # verify-open-to-spaces-screen <png_path> <expected_title_1> [<expected_title_2> ...]
    png_path = sys.argv[2]
    exp_titles = sys.argv[3:]
    rc, msg, green_ratio, w, h = _verify_spaces_screen_ocr(png_path, exp_titles)
    if rc != 0:
        sys.stderr.write(f"FAIL: {msg}\n")
        sys.exit(rc)
    print(f"PASS: Open To = Spaces screen rendered (green_ratio={green_ratio:.3f}, {w}x{h})")
elif cmd == "check-open-to":
    # check-open-to <state_json> <expected_value>
    state_path, expected_val = sys.argv[2], sys.argv[3]
    settings_obj, st_err = _extract_settings_obj(state_path)
    if st_err:
        sys.stderr.write(f"FAIL: {st_err}\n")
        sys.exit(1)
    got_val = settings_obj.get("open_to") if isinstance(settings_obj, dict) else None
    if got_val != expected_val:
        sys.stderr.write(f"FAIL: mobile_state.json open_to mismatch (got {got_val!r}, expected {expected_val!r})\n")
        sys.exit(1)
    print(f"PASS: mobile_state.json open_to={got_val}")
elif cmd == "check-ui-style":
    # check-ui-style <state_json> <expected_value> [context_label]
    if len(sys.argv) < 4:
        raise SystemExit("ERROR: check-ui-style requires <state_json> <expected_value> [context_label]")
    state_path, expected_val = sys.argv[2], sys.argv[3]
    ctx = sys.argv[4] if len(sys.argv) >= 5 else ""
    settings_obj, st_err = _extract_settings_obj(state_path)
    if st_err:
        sys.stderr.write(f"FAIL: {st_err}\n")
        sys.exit(1)
    got_val = settings_obj.get("ui_style") if isinstance(settings_obj, dict) else None
    if got_val != expected_val:
        sys.stderr.write(f"FAIL: mobile_state.json ui_style mismatch (got {got_val!r}, expected {expected_val!r})\n")
        sys.exit(1)
    suffix = f" {ctx}" if ctx else ""
    print(f"PASS: mobile_state.json ui_style={got_val}{suffix}")
elif cmd == "ocr-assert":
    # ocr-assert <png_path> [--must <regex>]... [--forbid <regex>]...
    # Exit codes: 0=pass, 1=missing --must (retryable while waiting paint), 2=matched --forbid (fatal), 3=OCR/image error (fatal)
    if len(sys.argv) < 3:
        raise SystemExit("ERROR: ocr-assert requires <png_path> [--must <re> | --forbid <re>]...")
    png_path = sys.argv[2]
    must_pats, forbid_pats = [], []
    i = 3
    while i < len(sys.argv):
        if sys.argv[i] == "--must" and i + 1 < len(sys.argv):
            must_pats.append(sys.argv[i + 1]); i += 2
        elif sys.argv[i] == "--forbid" and i + 1 < len(sys.argv):
            forbid_pats.append(sys.argv[i + 1]); i += 2
        else:
            raise SystemExit(f"ERROR: unknown ocr-assert arg: {sys.argv[i]}")
    try:
        _decode_png_rgb_rows(png_path, max_row=32)
        ocr_rows = _vision_ocr_rows(png_path)
    except Exception as exc:
        sys.stderr.write(f"FAIL: ocr-assert tool/OCR error on {png_path}: {exc}\n")
        sys.exit(3)
    row_texts = [r["text"] for r in ocr_rows]
    joined = "\n".join(row_texts)
    for pat in forbid_pats:
        if re.search(pat, joined, re.IGNORECASE):
            sys.stderr.write(f"FAIL: ocr-assert matched forbidden /{pat}/ in {png_path}; OCR rows={row_texts}\n")
            sys.exit(2)
    for pat in must_pats:
        if not re.search(pat, joined, re.IGNORECASE):
            sys.stderr.write(f"FAIL: ocr-assert missing /{pat}/ in {png_path}; OCR rows={row_texts}\n")
            sys.exit(1)
    print(f"PASS: ocr-assert verified ({png_path}, rows={len(row_texts)})")
elif cmd == "diff-region":
    # diff-region <png1> <png2> <y0_frac> <y1_frac> [min_ratio]
    if len(sys.argv) < 6:
        raise SystemExit("ERROR: diff-region requires <png1> <png2> <y0_frac> <y1_frac> [min_ratio]")
    p1, p2 = sys.argv[2], sys.argv[3]
    y0_f, y1_f = float(sys.argv[4]), float(sys.argv[5])
    min_ratio = float(sys.argv[6]) if len(sys.argv) >= 7 else 0.02
    w1, h1, bpp1, rows1 = _decode_png_rgb_rows(p1)
    w2, h2, bpp2, rows2 = _decode_png_rgb_rows(p2)
    if (w1, h1) != (w2, h2):
        sys.stderr.write(f"FAIL: diff-region dimension mismatch: {w1}x{h1} vs {w2}x{h2}\n")
        sys.exit(1)
    y0 = max(0, int(h1 * y0_f))
    y1 = min(h1, int(h1 * y1_f))
    if y1 <= y0 or w1 <= 0:
        sys.stderr.write(f"FAIL: diff-region empty band [{y0},{y1}) for {w1}x{h1}\n")
        sys.exit(1)
    total = w1 * (y1 - y0)
    changed = 0
    for y in range(y0, y1):
        r1 = rows1[y]
        r2 = rows2[y]
        for x in range(w1):
            o1 = x * bpp1
            o2 = x * bpp2
            if bpp1 == 4:
                a1 = r1[o1 + 3]
                c1r = (r1[o1] * a1 + 255 * (255 - a1) + 127) // 255
                c1g = (r1[o1 + 1] * a1 + 255 * (255 - a1) + 127) // 255
                c1b = (r1[o1 + 2] * a1 + 255 * (255 - a1) + 127) // 255
            else:
                c1r, c1g, c1b = r1[o1], r1[o1 + 1], r1[o1 + 2]
            if bpp2 == 4:
                a2 = r2[o2 + 3]
                c2r = (r2[o2] * a2 + 255 * (255 - a2) + 127) // 255
                c2g = (r2[o2 + 1] * a2 + 255 * (255 - a2) + 127) // 255
                c2b = (r2[o2 + 2] * a2 + 255 * (255 - a2) + 127) // 255
            else:
                c2r, c2g, c2b = r2[o2], r2[o2 + 1], r2[o2 + 2]
            if abs(c1r - c2r) + abs(c1g - c2g) + abs(c1b - c2b) > 30:
                changed += 1
    ratio = changed / max(1, total)
    if ratio < min_ratio:
        sys.stderr.write(f"FAIL: diff-region ratio={ratio:.4f} < {min_ratio:.4f} ({changed}/{total} px in [{y0_f},{y1_f}])\n")
        sys.exit(1)
    print(f"PASS: diff-region REGION_DIFF_RATIO={ratio:.4f} changed={changed}/{total}")
elif cmd == "check-space-emoji":
    # check-space-emoji <before_state_json> <after_state_json> <space_id> [expected_before] [expected_after]
    if len(sys.argv) < 5:
        raise SystemExit("ERROR: check-space-emoji requires <before_state_json> <after_state_json> <space_id> [expected_before] [expected_after]")
    before_path, after_path, space_id = sys.argv[2], sys.argv[3], sys.argv[4]
    exp_before = sys.argv[5] if len(sys.argv) >= 6 else "briefcase"
    exp_after = sys.argv[6] if len(sys.argv) >= 7 else "\U0001f680"
    def _read_unique_icon_key(path, label):
        with open(path, "r", encoding="utf-8") as sf:
            st = json.load(sf)
        spaces = st.get("spaces") if isinstance(st, dict) else None
        if not isinstance(spaces, list):
            sys.stderr.write(f"FAIL: check-space-emoji ({label}) missing spaces array in {path}\n")
            sys.exit(1)
        hits = [sp for sp in spaces if isinstance(sp, dict) and sp.get("id") == space_id]
        if len(hits) != 1:
            sys.stderr.write(f"FAIL: check-space-emoji ({label}) expected exactly 1 space {space_id!r} in {path}, found {len(hits)}\n")
            sys.exit(1)
        raw_icon = hits[0].get("icon_key")
        if not isinstance(raw_icon, str):
            sys.stderr.write(f"FAIL: check-space-emoji ({label}) icon_key for {space_id!r} must be str, got {type(raw_icon).__name__}: {raw_icon!r}\n")
            sys.exit(1)
        return raw_icon
    before_icon = _read_unique_icon_key(before_path, "before")
    after_icon = _read_unique_icon_key(after_path, "after")
    if before_icon != exp_before:
        sys.stderr.write(f"FAIL: check-space-emoji before icon_key for {space_id!r} mismatch: got {before_icon!r}, expected {exp_before!r}\n")
        sys.exit(1)
    if after_icon != exp_after or after_icon == before_icon:
        sys.stderr.write(f"FAIL: check-space-emoji after icon_key for {space_id!r} mismatch: before={before_icon!r}, after={after_icon!r}, expected={exp_after!r}\n")
        sys.exit(1)
    print(f"PASS: space {space_id} transitioned icon_key {before_icon} -> {after_icon}")
elif cmd == "check-tactile-log":
    # check-tactile-log <platform> <log_path> [--app-id <id>]
    if len(sys.argv) < 4:
        raise SystemExit("ERROR: check-tactile-log requires <platform> <log_path> [--app-id <id>]")
    plat = sys.argv[2]
    log_path = sys.argv[3]
    app_id = "surf.afk.zan"
    i = 4
    while i < len(sys.argv):
        if sys.argv[i] == "--app-id" and i + 1 < len(sys.argv):
            app_id = sys.argv[i + 1]; i += 2
        else:
            raise SystemExit(f"ERROR: unknown check-tactile-log arg: {sys.argv[i]}")
    errs = _scan_fatal_log_file(log_path, plat, app_id=app_id)
    if plat == "ios" and os.path.isfile(log_path):
        fatal_err_re = re.compile(r"\bFatal error\b")
        with open(log_path, "r", encoding="utf-8", errors="replace") as lf:
            for idx, line in enumerate(lf, 1):
                if fatal_err_re.search(line):
                    errs.append(f"log fatal pattern [iOS Fatal error] at line {idx}: {line.strip()[:220]}")
    if errs:
        sys.stderr.write(f"FAIL: tactile fatal log scan failed ({plat}, {log_path}):\n")
        for e in errs:
            sys.stderr.write(f"  - {e}\n")
        sys.exit(1)
    print(f"PASS: tactile fatal log scan clean ({plat}, {log_path})")
elif cmd == "write-tactile-summary":
    # write-tactile-summary <out_dir> <platform> <exit_code>
    from pathlib import Path
    import hashlib
    if len(sys.argv) < 5:
        raise SystemExit("ERROR: write-tactile-summary requires <out_dir> <platform> <exit_code>")
    out_dir = Path(sys.argv[2])
    plat = sys.argv[3]
    rc = int(sys.argv[4])
    summary = json.loads((out_dir / "summary.json").read_text(encoding="utf-8"))
    key_prefix = "IOS" if plat == "ios" else "ANDROID"
    lines = [
        f"GIT_SHA={summary['git_head']}",
        f"GIT_DIRTY={'true' if summary['git_dirty'] else 'false'}",
        f"{key_prefix}_ARTIFACT_SHA256={summary['artifact_sha256']}",
        f"TACTILE_{key_prefix}_EXIT_CODE={rc}",
        "RETRIES=0",
    ]
    (out_dir / "tactile-summary.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    sums = []
    for p in sorted(out_dir.rglob("*")):
        if not p.is_file() or p.name in ("sha256sums.txt", "run.log"):
            continue
        h = hashlib.sha256()
        with p.open("rb") as fh:
            for chunk in iter(lambda: fh.read(1024 * 1024), b""):
                h.update(chunk)
        sums.append(f"{h.hexdigest()}  ./{p.relative_to(out_dir).as_posix()}")
    (out_dir / "sha256sums.txt").write_text("\n".join(sums) + ("\n" if sums else ""), encoding="utf-8")
    print(f"PASS: wrote tactile-summary.txt and sha256sums.txt ({len(sums)} files)")
elif cmd == "verify-open-to-spaces":
    # verify-open-to-spaces <platform> <state_json> <relaunch_log> <server_log> <pre_lines> <png_path> <wv_or_empty> <exp_url::title> ... [--app-id <id>] [--forbid <sub1> ...]
    if len(sys.argv) < 9:
        raise SystemExit(
            "ERROR: verify-open-to-spaces requires <platform> <state_json> <relaunch_log> <server_log> <pre_lines> <png_path> <wv_or_empty> <exp_url::title> ..."
        )
    plat = sys.argv[2]
    state_path = sys.argv[3]
    relaunch_log = sys.argv[4]
    server_log = sys.argv[5]
    pre_lines = int(sys.argv[6])
    png_path = sys.argv[7]
    wv = sys.argv[8]
    rest = sys.argv[9:]
    expected = []
    forbidden = []
    app_id = "surf.afk.zan"
    in_forbid = False
    i = 0
    while i < len(rest):
        tok = rest[i]
        if tok == "--forbid":
            in_forbid = True
            i += 1
            continue
        if tok == "--app-id":
            if i + 1 >= len(rest):
                raise SystemExit("ERROR: verify-open-to-spaces --app-id requires a value")
            app_id = rest[i + 1]
            i += 2
            continue
        if in_forbid:
            forbidden.append(tok)
        else:
            u, t = tok.split("::", 1)
            expected.append((u, t))
        i += 1
    errs = []
    settings_obj, st_err = _extract_settings_obj(state_path)
    if st_err:
        errs.append(st_err)
    elif not isinstance(settings_obj, dict) or settings_obj.get("open_to") != "spaces":
        got_ot = settings_obj.get("open_to") if isinstance(settings_obj, dict) else "<missing settings>"
        errs.append(f"mobile_state.json open_to must be 'spaces' (got {got_ot!r})")
    errs.extend(
        verify_artifacts(state_path, relaunch_log, expected, forbidden, plat, webview_version=wv or None, app_id=app_id)
    )
    if not os.path.isfile(server_log):
        errs.append(f"smoke server log missing at {server_log}")
    else:
        with open(server_log, "r", encoding="utf-8", errors="replace") as slf:
            slines = slf.readlines()
        if pre_lines < 0 or pre_lines > len(slines):
            errs.append(f"invalid pre_lines={pre_lines} for server log with {len(slines)} lines")
        else:
            page_hits = [
                ln.strip() for ln in slines[pre_lines:]
                if re.search(r'"(?:GET|HEAD)\s+/(?:page-a|page-b)(?:[/?#\s]|")', ln)
            ]
            if page_hits:
                errs.append(
                    f"unexpected /page-a or /page-b request(s) after Open To = Spaces cold start "
                    f"({len(page_hits)}): {page_hits[0][:200]}"
                )
    ocr_rc, ocr_msg, green_ratio, w, h = _verify_spaces_screen_ocr(png_path, [t for _, t in expected])
    if ocr_rc != 0:
        errs.append(ocr_msg)
    if errs:
        sys.stderr.write("FAIL: Open To = Spaces cold-start assertions failed:\n")
        for e in errs:
            sys.stderr.write(f"  - {e}\n")
        sys.exit(1)
    print(
        f"PASS: Open To = Spaces cold-start verified "
        f"(platform={plat}, open_to=spaces, tabs={len(expected)}, new_page_requests=0, green_ratio={green_ratio:.3f}, {w}x{h})"
    )
elif cmd == "verify-bottom-line-visible":
    # verify-bottom-line-visible <before_png> <tap_x> <tap_y> <screen_w> <screen_h>
    if len(sys.argv) < 7:
        sys.stderr.write("FAIL: verify-bottom-line-visible requires <before_png> <tap_x> <tap_y> <screen_w> <screen_h>\n")
        sys.exit(1)
    before_png = sys.argv[2]
    try:
        tap_x = float(sys.argv[3])
        tap_y = float(sys.argv[4])
        screen_w = float(sys.argv[5])
        screen_h = float(sys.argv[6])
    except ValueError as exc:
        sys.stderr.write(f"FAIL: invalid tap/screen arguments for verify-bottom-line-visible: {exc}\n")
        sys.exit(1)
    if screen_w <= 0 or screen_h <= 0 or not (0 <= tap_x < screen_w) or not (0 <= tap_y < screen_h):
        sys.stderr.write(
            f"FAIL: tap/screen bounds invalid for verify-bottom-line-visible "
            f"(tap=({tap_x}, {tap_y}), screen={screen_w}x{screen_h})\n"
        )
        sys.exit(1)
    try:
        bw, bh, bbpp, brows = _decode_png_rgb_rows(before_png)
    except Exception as exc:
        sys.stderr.write(f"FAIL: invalid bottom-line screenshot {before_png}: {exc}\n")
        sys.exit(1)
    px = min(bw - 1, max(0, int(round(tap_x * bw / screen_w))))
    py = min(bh - 1, max(0, int(round(tap_y * bh / screen_h))))
    def _is_yellow_at(row_bytes, x_idx):
        bi = x_idx * bbpp
        br, bg, bb = row_bytes[bi], row_bytes[bi + 1], row_bytes[bi + 2]
        if bbpp == 4:
            ba = row_bytes[bi + 3]
            br = (br * ba + 255 * (255 - ba)) // 255
            bg = (bg * ba + 255 * (255 - ba)) // 255
            bb = (bb * ba + 255 * (255 - ba)) // 255
        return br >= 210 and bg >= 175 and bb <= 70

    y0 = int(bh * 0.60)
    yellow_px = 0
    cur_consec = 0
    cur_start = None
    max_consec = 0
    max_row_ratio = 0.0
    qualified_bands = []
    for y in range(y0, bh):
        brow = brows[y]
        row_y = 0
        for x in range(bw):
            if _is_yellow_at(brow, x):
                yellow_px += 1
                row_y += 1
        row_ratio = row_y / max(1, bw)
        if row_ratio > max_row_ratio:
            max_row_ratio = row_ratio
        if 4 * row_y >= bw:
            if cur_consec == 0:
                cur_start = y
            cur_consec += 1
            if cur_consec > max_consec:
                max_consec = cur_consec
        else:
            if cur_consec >= 8 and cur_start is not None:
                qualified_bands.append((cur_start, y - 1))
            cur_consec = 0
            cur_start = None
    if cur_consec >= 8 and cur_start is not None:
        qualified_bands.append((cur_start, bh - 1))

    tap_in_band = any(bs <= py <= be for bs, be in qualified_bands)
    rx = max(6, bw // 40)
    ry = max(4, bh // 120)
    nx0, nx1 = max(0, px - rx), min(bw - 1, px + rx)
    ny0, ny1 = max(0, py - ry), min(bh - 1, py + ry)
    tap_box_yellow = 0
    tap_box_total = 0
    for y in range(ny0, ny1 + 1):
        brow = brows[y]
        for x in range(nx0, nx1 + 1):
            tap_box_total += 1
            if _is_yellow_at(brow, x):
                tap_box_yellow += 1
    tap_yellow_ratio = tap_box_yellow / max(1, tap_box_total)

    if yellow_px < 200 or max_consec < 8 or not tap_in_band or tap_yellow_ratio < 0.30:
        sys.stderr.write(
            f"FAIL: last-line yellow target not covering tap point in {before_png} "
            f"(yellow_px={yellow_px}, consec_rows={max_consec}, max_row_ratio={max_row_ratio:.3f}, "
            f"tap_px=({px},{py}), tap_in_band={tap_in_band}, tap_yellow_ratio={tap_yellow_ratio:.3f}, "
            f"bands={qualified_bands}, {bw}x{bh})\n"
        )
        sys.exit(1)
    print(
        f"PASS: bottom-line yellow target painted verified "
        f"(yellow_px={yellow_px}, consec_rows={max_consec}, max_row_ratio={max_row_ratio:.2f}, "
        f"tap_px=({px},{py}), tap_yellow_ratio={tap_yellow_ratio:.2f}, {bw}x{bh})"
    )
elif cmd == "verify-bottom-line-tap":
    # verify-bottom-line-tap <before_png> <after_png> <req_log> <pre_lines>
    before_png, after_png, req_log, pre_lines = sys.argv[2], sys.argv[3], sys.argv[4], int(sys.argv[5])
    ok_req, msg_req, _ = check_request_log(req_log, pre_lines, "/page-a-bottom-hit")
    if not ok_req:
        sys.stderr.write(f"FAIL: bottom-line tap HTTP assertion failed: {msg_req}\n")
        sys.exit(1)
    bw, bh, bbpp, brows = _decode_png_rgb_rows(before_png)
    aw, ah, abpp, arows = _decode_png_rgb_rows(after_png)
    if bw != aw or bh != ah:
        sys.stderr.write(f"FAIL: before/after screenshot dimensions mismatch ({bw}x{bh} vs {aw}x{ah})\n")
        sys.exit(1)
    y0 = int(bh * 0.60)
    yellow_before = 0
    green_after = 0
    transitioned = 0
    cur_consec = 0
    max_consec = 0
    max_row_ratio = 0.0
    for y in range(y0, bh):
        brow = brows[y]
        arow = arows[y]
        row_trans = 0
        for x in range(bw):
            bi = x * bbpp
            ai = x * abpp
            br, bg, bb = brow[bi], brow[bi + 1], brow[bi + 2]
            if bbpp == 4:
                ba = brow[bi + 3]
                br = (br * ba + 255 * (255 - ba)) // 255
                bg = (bg * ba + 255 * (255 - ba)) // 255
                bb = (bb * ba + 255 * (255 - ba)) // 255
            ar, ag, ab = arow[ai], arow[ai + 1], arow[ai + 2]
            if abpp == 4:
                aa = arow[ai + 3]
                ar = (ar * aa + 255 * (255 - aa)) // 255
                ag = (ag * aa + 255 * (255 - aa)) // 255
                ab = (ab * aa + 255 * (255 - aa)) // 255
            is_y = br >= 210 and bg >= 175 and bb <= 70
            is_g = ar <= 70 and ag >= 160 and 45 <= ab <= 135
            if is_y:
                yellow_before += 1
            if is_g:
                green_after += 1
            if is_y and is_g:
                transitioned += 1
                row_trans += 1
        row_ratio = row_trans / max(1, bw)
        if row_ratio > max_row_ratio:
            max_row_ratio = row_ratio
        if 4 * row_trans >= bw:
            cur_consec += 1
            if cur_consec > max_consec:
                max_consec = cur_consec
        else:
            cur_consec = 0
    if yellow_before < 200:
        sys.stderr.write(f"FAIL: last-line yellow target not visible above floating bar before tap (yellow_px={yellow_before})\n")
        sys.exit(1)
    if green_after < 200:
        sys.stderr.write(f"FAIL: last-line tapped green state not visible after tap (green_px={green_after})\n")
        sys.exit(1)
    if transitioned < 200 or max_consec < 8:
        sys.stderr.write(
            f"FAIL: bottom-line same-coordinate yellow->green transition failed "
            f"(transitioned_px={transitioned}, consec_rows={max_consec}, max_row_ratio={max_row_ratio:.3f}, "
            f"yellow_before={yellow_before}, green_after={green_after})\n"
        )
        sys.exit(1)
    print(
        f"PASS: bottom-line visible & tappable verified "
        f"(yellow_before={yellow_before}px, green_after={green_after}px, transitioned={transitioned}px, "
        f"consec_rows={max_consec}, max_row_ratio={max_row_ratio:.2f}, {msg_req})"
    )
elif cmd == "verify-ios-privacy-snapshot":
    # verify-ios-privacy-snapshot <fg_png> <splashboard_dir> <out_bg_png> <min_mtime_float> [--bundle-id <id>] [--before-snaps <file>]
    fg_png, snap_dir, out_bg_png, min_mtime = sys.argv[2], sys.argv[3], sys.argv[4], float(sys.argv[5])
    bundle_id = "surf.afk.zan"
    before_snaps_path = ""
    i = 6
    while i < len(sys.argv):
        if sys.argv[i] == "--bundle-id" and i + 1 < len(sys.argv):
            bundle_id = sys.argv[i + 1]
            i += 2
        elif sys.argv[i] == "--before-snaps" and i + 1 < len(sys.argv):
            before_snaps_path = sys.argv[i + 1]
            i += 2
        else:
            raise SystemExit(f"ERROR: unknown verify-ios-privacy-snapshot arg: {sys.argv[i]}")
    fw, fh, fbpp, frows = _decode_png_rgb_rows(fg_png)
    total_px = max(1, fw * fh)
    purple_fg = 0
    for row in frows:
        for x in range(0, len(row) - 2, fbpp):
            r, g, b = row[x], row[x + 1], row[x + 2]
            if 45 <= r <= 120 and g <= 55 and 105 <= b <= 185:
                purple_fg += 1
    fg_ratio = purple_fg / total_px
    if fg_ratio < 0.20:
        sys.stderr.write(f"FAIL: foreground incognito screenshot lacks expected #4A148C content (purple_ratio={fg_ratio:.3f})\n")
        sys.exit(1)
    before_map = {}
    if before_snaps_path and os.path.isfile(before_snaps_path):
        with open(before_snaps_path, "r", encoding="utf-8", errors="replace") as bf:
            for ln in bf:
                parts = ln.rstrip("\n").split("\t")
                if len(parts) >= 2:
                    try:
                        before_map[parts[0]] = float(parts[1])
                    except ValueError:
                        pass
    scene_dir = os.path.join(snap_dir, f"sceneID:{bundle_id}-default")
    cands = []
    stale_count = 0
    if os.path.isdir(scene_dir):
        for fn in os.listdir(scene_dir):
            if fn.endswith((".ktx", ".png")):
                fp = os.path.join(scene_dir, fn)
                if not os.path.isfile(fp):
                    continue
                mt = os.path.getmtime(fp)
                sz = os.path.getsize(fp)
                if mt < min_mtime:
                    stale_count += 1
                    continue
                if fn in before_map and mt <= before_map[fn]:
                    stale_count += 1
                    continue
                cands.append((mt, sz, fp))
    cands.sort(reverse=True)
    if not cands:
        sys.stderr.write(
            f"FAIL: no fresh SplashBoard background snapshot (>= {min_mtime:.3f}) found under {scene_dir} "
            f"(ignored_stale={stale_count})\n"
        )
        sys.exit(1)
    if cands:
        swift_ktx = (
            "import Foundation\nimport Metal\nimport MetalKit\nimport ImageIO\nimport UniformTypeIdentifiers\n"
            "let src = URL(fileURLWithPath: CommandLine.arguments[1])\n"
            "let dst = URL(fileURLWithPath: CommandLine.arguments[2])\n"
            "let forceSwapRB = CommandLine.arguments.count > 3 && CommandLine.arguments[3] == \"1\"\n"
            "guard let dev = MTLCreateSystemDefaultDevice() else { exit(2) }\n"
            "let loader = MTKTextureLoader(device: dev)\n"
            "guard let tex = try? loader.newTexture(URL: src, options: [.SRGB: false, .textureUsage: NSNumber(value: MTLTextureUsage.shaderRead.rawValue)]) else { exit(3) }\n"
            "let w = tex.width, h = tex.height\n"
            "guard w > 0, h > 0 else { exit(3) }\n"
            "let kernel = \"\"\"\n"
            "#include <metal_stdlib>\n"
            "using namespace metal;\n"
            "kernel void sample_rgba8(texture2d<float, access::sample> img [[texture(0)]], device uchar4* out [[buffer(0)]], uint2 xy [[thread_position_in_grid]]) {\n"
            "  if (xy.x >= img.get_width() || xy.y >= img.get_height()) return;\n"
            "  constexpr sampler nearest(coord::pixel, filter::nearest);\n"
            "  float4 c = clamp(img.sample(nearest, float2(xy) + 0.5), 0.0, 1.0);\n"
            "  out[xy.x + xy.y * img.get_width()] = uchar4(round(c * 255.0));\n"
            "}\n"
            "\"\"\"\n"
            "guard let lib = try? dev.makeLibrary(source: kernel, options: nil),\n"
            "      let fn = lib.makeFunction(name: \"sample_rgba8\"),\n"
            "      let pipe = try? dev.makeComputePipelineState(function: fn),\n"
            "      let outBuf = dev.makeBuffer(length: w * h * 4, options: .storageModeShared),\n"
            "      let q = dev.makeCommandQueue(),\n"
            "      let cb = q.makeCommandBuffer(),\n"
            "      let enc = cb.makeComputeCommandEncoder() else { exit(4) }\n"
            "enc.setComputePipelineState(pipe)\n"
            "enc.setTexture(tex, index: 0)\n"
            "enc.setBuffer(outBuf, offset: 0, index: 0)\n"
            "enc.dispatchThreads(MTLSize(width: w, height: h, depth: 1), threadsPerThreadgroup: MTLSize(width: 8, height: 8, depth: 1))\n"
            "enc.endEncoding()\n"
            "cb.commit()\n"
            "cb.waitUntilCompleted()\n"
            "guard cb.status == .completed else { exit(5) }\n"
            "let ptr = outBuf.contents().assumingMemoryBound(to: UInt8.self)\n"
            "var buf = [UInt8](UnsafeBufferPointer(start: ptr, count: w * h * 4))\n"
            "let doSwap = forceSwapRB && (tex.pixelFormat == .rgba8Unorm || tex.pixelFormat == .rgba8Unorm_srgb)\n"
            "if doSwap {\n"
            "  var idx = 0\n"
            "  while idx + 2 < buf.count {\n"
            "    let tmp = buf[idx]; buf[idx] = buf[idx + 2]; buf[idx + 2] = tmp\n"
            "    idx += 4\n"
            "  }\n"
            "}\n"
            "let cs = CGColorSpaceCreateDeviceRGB()\n"
            "guard let ctx = CGContext(data: &buf, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4, space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue),\n"
            "      let img = ctx.makeImage(),\n"
            "      let dest = CGImageDestinationCreateWithURL(dst as CFURL, UTType.png.identifier as CFString, 1, nil) else { exit(6) }\n"
            "CGImageDestinationAddImage(dest, img, nil)\n"
            "if !CGImageDestinationFinalize(dest) { exit(7) }\n"
            "print(\"DECODED \\(w)x\\(h) pixel_format=\\(tex.pixelFormat.rawValue) swap_rb=\\(doSwap)\")\n"
        )
    KTX1_MAGIC = b"\xABKTX 11\xBB\r\n\x1A\n"
    swift_ktx_path = None
    newest_info = None
    try:
        for cand_idx, (snap_mtime, snap_size, snap_path) in enumerate(cands):
            if snap_size == 0:
                sys.stderr.write(f"FAIL: SplashBoard background snapshot is empty: {snap_path}\n")
                sys.exit(1)
            target_png = out_bg_png if cand_idx == 0 else f"{out_bg_png}.cand{cand_idx}.png"
            pixel_fmt = "png"
            if snap_path.endswith(".png"):
                try:
                    bw, bh, bbpp, brows = _decode_png_rgb_rows(snap_path)
                except Exception as exc:
                    sys.stderr.write(f"FAIL: corrupt PNG SplashBoard snapshot {snap_path}: {exc}\n")
                    sys.exit(1)
                bp = 0
                for row in brows:
                    for x in range(0, len(row) - 2, bbpp):
                        r, g, b = row[x], row[x + 1], row[x + 2]
                        if 45 <= r <= 120 and g <= 55 and 105 <= b <= 185:
                            bp += 1
                bg_purple_ratio = bp / max(1, bw * bh)
                if cand_idx == 0 and os.path.abspath(snap_path) != os.path.abspath(out_bg_png):
                    with open(snap_path, "rb") as src_f, open(out_bg_png, "wb") as dst_f:
                        dst_f.write(src_f.read())
                if bg_purple_ratio >= 0.01:
                    sys.stderr.write(
                        f"FAIL: iOS background PNG privacy snapshot {os.path.basename(snap_path)} leaked incognito purple pixels (purple_ratio={bg_purple_ratio:.4f})\n"
                    )
                    sys.exit(1)
            elif snap_path.endswith(".ktx"):
                with open(snap_path, "rb") as kf:
                    hdr = kf.read(80)
                swap_rb = "0"
                if hdr.startswith(KTX1_MAGIC):
                    if len(hdr) < 64:
                        sys.stderr.write(f"FAIL: truncated KTX1 header ({len(hdr)}B) in {snap_path}\n")
                        sys.exit(1)
                    endian_le = struct.unpack("<I", hdr[12:16])[0]
                    if endian_le == 0x04030201:
                        endian_fmt = "<"
                    elif endian_le == 0x01020304:
                        endian_fmt = ">"
                    else:
                        sys.stderr.write(f"FAIL: invalid KTX1 endianness marker {hex(endian_le)} in {snap_path}\n")
                        sys.exit(1)
                    gl_format = struct.unpack(endian_fmt + "I", hdr[24:28])[0]
                    if gl_format in (0x80E0, 0x80E1):
                        swap_rb = "1"
                if sys.platform != "darwin":
                    sys.stderr.write(f"FAIL: Metal KTX decoder unavailable on non-darwin platform ({sys.platform})\n")
                    sys.exit(1)
                if swift_ktx_path is None:
                    with tempfile.NamedTemporaryFile("w", suffix=".swift", delete=False) as tf:
                        tf.write(swift_ktx)
                        swift_ktx_path = tf.name
                p = subprocess.run(["swift", swift_ktx_path, snap_path, target_png, swap_rb], text=True, capture_output=True, timeout=60)
                if p.returncode != 0 or not os.path.isfile(target_png) or os.path.getsize(target_png) == 0:
                    sys.stderr.write(
                        f"FAIL: failed to decode KTX SplashBoard snapshot {snap_path} (rc={p.returncode}, stderr={p.stderr.strip()})\n"
                    )
                    sys.exit(1)
                m_fmt = re.search(r"pixel_format=(\d+)", p.stdout)
                pixel_fmt = m_fmt.group(1) if m_fmt else "unknown"
                bw, bh, bbpp, brows = _decode_png_rgb_rows(target_png)
                bp = 0
                for row in brows:
                    for x in range(0, len(row) - 2, bbpp):
                        r, g, b = row[x], row[x + 1], row[x + 2]
                        if 45 <= r <= 120 and g <= 55 and 105 <= b <= 185:
                            bp += 1
                bg_purple_ratio = bp / max(1, bw * bh)
                if cand_idx > 0:
                    try:
                        os.unlink(target_png)
                    except OSError:
                        pass
                if bg_purple_ratio >= 0.01:
                    sys.stderr.write(
                        f"FAIL: iOS background KTX privacy snapshot {os.path.basename(snap_path)} leaked incognito purple pixels "
                        f"(pixel_format={pixel_fmt}, purple_ratio={bg_purple_ratio:.4f})\n"
                    )
                    sys.exit(1)
            if cand_idx == 0:
                newest_info = (os.path.basename(snap_path), snap_size, pixel_fmt, bg_purple_ratio)
    finally:
        if swift_ktx_path is not None:
            try:
                os.unlink(swift_ktx_path)
            except OSError:
                pass
    snap_name, snap_size, pixel_fmt, bg_purple_ratio = newest_info
    print(
        f"PASS: iOS background privacy snapshot verified "
        f"(fg_purple={fg_ratio:.3f}, checked={len(cands)}, snapshot={snap_name}, size={snap_size}B, "
        f"decoded_png=True, pixel_format={pixel_fmt}, bg_purple={bg_purple_ratio:.4f})"
    )
elif cmd == "verify-relaunch-paint":
    # verify-relaunch-paint <png_path>
    png_path = sys.argv[2]
    try:
        green_ratio, white_ratio, w, h = _measure_page_b_green_ratio(png_path)
    except Exception as exc:
        sys.stderr.write(f"FAIL: invalid relaunch screenshot {png_path}: {exc}\n")
        sys.exit(1)
    if green_ratio < 0.35:
        sys.stderr.write(
            f"FAIL: relaunch Page B appears blank/unpainted in {png_path} "
            f"(green_ratio={green_ratio:.3f} < 0.35, white_ratio={white_ratio:.3f}, {w}x{h})\n"
        )
        sys.exit(1)
    print(f"PASS: relaunch Page B painted verified (green_ratio={green_ratio:.3f}, white_ratio={white_ratio:.3f}, {w}x{h})")
elif cmd == "verify-required-artifacts":
    # verify-required-artifacts <platform> <out_dir>
    plat, odir = sys.argv[2], sys.argv[3]
    try:
        req_files, missing, _ = verify_required_artifacts(plat, odir)
    except ValueError as exc:
        raise SystemExit(f"ERROR: {exc}")
    if missing:
        sys.stderr.write(f"FAIL: mandatory smoke artifacts incomplete for {plat}:\n")
        for m in missing:
            sys.stderr.write(f"  - {m}\n")
        sys.exit(1)
    print(f"PASS: all {len(req_files)} mandatory {plat} smoke artifacts present and non-empty")
elif cmd == "summarize-rounds":
    # summarize-rounds <out_dir> <platform> [--tactile] <rc1> [rc2 ...]
    out_dir = sys.argv[2]
    plat = sys.argv[3]
    rest = sys.argv[4:]
    tactile_mode = False
    if rest and rest[0] == "--tactile":
        tactile_mode = True
        rest = rest[1:]
    summary_path = os.path.join(out_dir, "summary.json")
    with open(summary_path, "r", encoding="utf-8") as sf:
        data = json.load(sf)
    artifact_missing = False
    for n, code in enumerate(map(int, rest), 1):
        name = f"round-{n}"
        rdir = os.path.join(out_dir, name)
        if tactile_mode:
            req = [
                "smoke-server.log",
                f"{plat}-01-settings-tactile-selected.png",
                f"{plat}-02b-edit-space-icons.png",
                f"{plat}-02c-edit-space-emoji.png",
                f"{plat}-02e-tactile-page.png",
                f"{plat}-03-tactile-page-sheet.png",
                f"{plat}-04-after-cold-relaunch-tactile.png",
                f"{plat}-05-after-cold-relaunch-tactile-spaces.png",
                f"{plat}-mobile_state-before-kill.json",
                f"{plat}-mobile_state-after-emoji.json",
                f"{plat}-mobile_state-after-relaunch.json",
                "android-logcat.txt" if plat == "android" else "ios-console.log",
            ]
            round_errs = [
                f"{f} (missing or empty)"
                for f in req
                if not (os.path.isfile(os.path.join(rdir, f)) and os.path.getsize(os.path.join(rdir, f)) > 0)
            ]
            relaunch_ms = None
        else:
            _, round_errs, relaunch_ms = verify_required_artifacts(plat, rdir)
        if code == 0 and round_errs:
            sys.stderr.write(f"FAIL: {name} exited 0 but mandatory artifacts failed: {'; '.join(round_errs)}\n")
            code = 1
            artifact_missing = True
        data["rounds"].append(dict(round=n, exit_code=code, dir=name,
                                   relaunch_first_200_ms=relaunch_ms))
        data["rounds_passed"] += (code == 0)
    with open(summary_path, "w", encoding="utf-8") as sf:
        sf.write(json.dumps(data, indent=2) + "\n")
    if artifact_missing:
        sys.exit(1)
elif cmd == "verify":
    # verify <platform> <state_json> <log_file> <webview_ver_or_empty> <exp_url::title> ... [--app-id <id>] --forbid <sub1> ...
    platform = sys.argv[2]
    state_json = sys.argv[3]
    log_file = sys.argv[4]
    wv = sys.argv[5]
    rest = sys.argv[6:]
    expected = []
    forbidden = []
    app_id = "surf.afk.zan"
    in_forbid = False
    i = 0
    while i < len(rest):
        tok = rest[i]
        if tok == "--forbid":
            in_forbid = True
            i += 1
            continue
        if tok == "--app-id":
            if i + 1 >= len(rest):
                raise SystemExit("ERROR: verify --app-id requires a value")
            app_id = rest[i + 1]
            i += 2
            continue
        if in_forbid:
            forbidden.append(tok)
        else:
            u, t = tok.split("::", 1)
            expected.append((u, t))
        i += 1
    errs = verify_artifacts(state_json, log_file, expected, forbidden, platform, webview_version=wv or None, app_id=app_id)
    if errs:
        sys.stderr.write("FAIL: mechanical smoke assertions failed:\n")
        for e in errs:
            sys.stderr.write(f"  - {e}\n")
        sys.exit(1)
    print(f"PASS: mechanical smoke assertions passed ({platform}, {len(expected)} expected normal tabs, 0 incognito leaks, 0 fatal log errors)")
else:
    raise SystemExit(f"ERROR: unknown internal engine command: {cmd}")
PY
}

run_py_engine() {
  ( run_py_engine_exec "$@" )
}

start_smoke_server() {
  local bind_host="$1"
  local tls_cert="${2:-}"
  local tls_key="${3:-}"
  local scheme="http"
  local curl_args=(-fsS)
  if [ -n "$tls_cert" ] && [ -n "$tls_key" ]; then
    scheme="https"
    curl_args+=(-k)
  fi
  local port_file="$OUT_DIR/smoke-server.port"
  local req_log="$OUT_DIR/smoke-server.log"
  rm -f "$port_file" "$req_log"
  ( run_py_engine_exec serve "$bind_host" "$port_file" "$req_log" "$tls_cert" "$tls_key" ) &
  HTTP_SERVER_PID=$!
  local i
  for i in $(seq 1 50); do
    if ! kill -0 "$HTTP_SERVER_PID" 2>/dev/null; then
      echo "ERROR: smoke ${scheme} server process exited prematurely" >&2
      exit 1
    fi
    if [ -s "$port_file" ]; then
      SMOKE_PORT="$(tr -d '[:space:]' < "$port_file")"
      if run_with_timeout 5 curl "${curl_args[@]}" "${scheme}://127.0.0.1:${SMOKE_PORT}/health" >/dev/null 2>&1; then
        echo "[server] deterministic smoke (${scheme}) server ready on ${bind_host}:${SMOKE_PORT} (pid=$HTTP_SERVER_PID)"
        return 0
      fi
    fi
    sleep 0.2
  done
  echo "ERROR: smoke ${scheme} server failed to start within 10s" >&2
  exit 1
}

# --- Android Emulator Flow ---

acquire_emu_lock() {
  local port="$1"
  local candidate_lock="${TMPDIR:-/tmp}/zan-sim-smoke-port-${port}.lock"
  if mkdir "$candidate_lock" 2>/dev/null; then
    LOCK_DIR="$candidate_lock"
    return 0
  fi
  return 1
}

adb_reverse_list_has_device_port() {
  local port="$1"
  awk -v target="tcp:${port}" '$2 == target { found = 1 } END { exit(found ? 0 : 1) }'
}

CAPTURE_LOGCAT_SEQ=0
capture_android_logcat() {
  local serial="$1" dest_path="$2" timeout_sec="${3:-25}"
  if [ -d "$dest_path" ]; then
    echo "FAIL: Android logcat target is a directory: $dest_path" >&2
    return 1
  fi
  if [ -e "$dest_path" ] || [ -L "$dest_path" ]; then
    if ! rm -f "$dest_path"; then
      echo "FAIL: cannot remove existing Android logcat target: $dest_path" >&2
      return 1
    fi
  fi
  CAPTURE_LOGCAT_SEQ=$(( CAPTURE_LOGCAT_SEQ + 1 ))
  local guest_tmp="/data/local/tmp/zan-logcat-$$-${CAPTURE_LOGCAT_SEQ}-${RANDOM}.log"
  local rc=0
  run_with_timeout "$timeout_sec" adb -s "$serial" shell "logcat -d > '$guest_tmp'" || rc=$?
  if [ "$rc" -ne 0 ]; then
    echo "FAIL: failed to dump Android logcat to guest temp file ($guest_tmp) on $serial (rc=$rc)" >&2
  else
    run_with_timeout "$timeout_sec" adb -s "$serial" pull "$guest_tmp" "$dest_path" >/dev/null || rc=$?
    if [ "$rc" -ne 0 ]; then
      echo "FAIL: failed to pull Android logcat ($guest_tmp -> $dest_path) from $serial (rc=$rc)" >&2
    elif [ ! -f "$dest_path" ] || [ ! -s "$dest_path" ]; then
      rc=1
      echo "FAIL: captured Android logcat is missing or empty regular file: $dest_path" >&2
    fi
  fi
  local rm_rc=0
  run_with_timeout 10 adb -s "$serial" shell "rm -f '$guest_tmp'" >/dev/null 2>&1 || rm_rc=$?
  if [ "$rm_rc" -ne 0 ]; then
    rm_rc=0
    run_with_timeout 10 adb -s "$serial" shell "rm -f '$guest_tmp'" >/dev/null 2>&1 || rm_rc=$?
    if [ "$rm_rc" -ne 0 ]; then
      echo "WARNING: failed to remove guest temp logcat $guest_tmp on $serial (rc=$rm_rc)" >&2
    fi
  fi
  if [ "$rc" -ne 0 ]; then
    rm -f "$dest_path" >/dev/null 2>&1 || true
  fi
  return "$rc"
}

acquire_free_emu_port() {
  local used port
  used="$(run_with_timeout 15 adb devices 2>/dev/null | awk '/^emulator-[0-9]+/{sub(/^emulator-/,"",$1); print $1}')"
  for port in 5564 5566 5568 5570 5572 5574 5576 5578 5580 5582; do
    if printf '%s\n' "$used" | grep -qx "$port"; then
      continue
    fi
    if acquire_emu_lock "$port"; then
      PICKED_EMU_PORT="$port"
      return 0
    fi
  done
  echo "ERROR: no free unlocked Android emulator port in 5564..5582" >&2
  exit 1
}

android_enforce_ascii_ime() {
  local serial="$1"
  local raw_default raw_hard_kb raw_imes ime latin_ime=""
  local non_ascii_imes=()

  if ! raw_default="$(run_with_timeout 15 adb -s "$serial" shell settings get secure default_input_method </dev/null)"; then
    echo "FAIL: could not read default_input_method on $serial" >&2
    exit 1
  fi
  if ! raw_hard_kb="$(run_with_timeout 15 adb -s "$serial" shell settings get secure show_ime_with_hard_keyboard </dev/null)"; then
    echo "FAIL: could not read show_ime_with_hard_keyboard on $serial" >&2
    exit 1
  fi
  if ! raw_imes="$(run_with_timeout 15 adb -s "$serial" shell ime list -s </dev/null)"; then
    echo "FAIL: could not list IMEs on $serial" >&2
    exit 1
  fi

  SAVED_DEFAULT_IME="$(printf '%s' "$raw_default" | tr -d '\r')"
  PREV_SHOW_IME_HARD_KB="$(printf '%s' "$raw_hard_kb" | tr -d '\r')"

  # Phase 1: parse IME list completely before mutating anything (avoids adb consuming loop stdin)
  echo "[android] available IMEs:"
  while IFS= read -r ime; do
    ime="${ime%$'\r'}"
    [ -n "$ime" ] || continue
    printf '  %s\n' "$ime"
    case "$ime" in
      *latin*|*LatinIME*)
        if [ -z "$latin_ime" ]; then latin_ime="$ime"; fi
        ;;
      *pinyin*|*chinese*|*zh*|*sogou*|*baidu*|*cjk*|*japanese*|*korean*)
        non_ascii_imes+=("$ime")
        ;;
    esac
  done <<< "$raw_imes"

  if [ -z "$latin_ime" ] && [ "${#non_ascii_imes[@]}" -gt 0 ]; then
    echo "FAIL: non-ASCII IME detected on $serial but no ASCII Latin IME is available to switch to" >&2
    exit 1
  fi

  # Phase 2: disable non-ASCII IMEs with stdin redirected from /dev/null
  if [ "${#non_ascii_imes[@]}" -gt 0 ]; then
    for ime in "${non_ascii_imes[@]}"; do
      echo "[android] disabling non-ASCII IME: $ime"
      if run_with_timeout 15 adb -s "$serial" shell ime disable "$ime" </dev/null >/dev/null 2>&1; then
        DISABLED_IMES+=("$ime")
      fi
    done
  fi

  if [ -n "$latin_ime" ]; then
    echo "[android] activating ASCII Latin IME: $latin_ime"
    if ! run_with_timeout 15 adb -s "$serial" shell ime enable "$latin_ime" </dev/null >/dev/null 2>&1 || \
       ! run_with_timeout 15 adb -s "$serial" shell ime set "$latin_ime" </dev/null >/dev/null 2>&1; then
      echo "FAIL: could not enable/activate ASCII Latin IME '$latin_ime' on $serial" >&2
      exit 1
    fi
  fi

  run_with_timeout 15 adb -s "$serial" shell settings put secure show_ime_with_hard_keyboard 0 </dev/null >/dev/null 2>&1 || true
}

android_search_field_y() {
  local serial="$1"
  local screen_w="$2"
  local screen_h="$3"
  # (the display's density in dpi; where none is given, a 411pt-wide phone's)
  local dpi="${4:-}"
  [[ "$dpi" =~ ^[1-9][0-9]*$ ]] || dpi=$(( (screen_w < screen_h ? screen_w : screen_h) * 160 / 411 ))
  local default_y=$(( screen_h - 262 * dpi / 160 ))
  local td win_dump im_dump parsed y ime_top win_rc=0 im_rc=0
  td="$(mktemp -d "${TMPDIR:-/tmp}/zan-android-ime.XXXXXX")"
  win_dump="$td/window.txt"
  im_dump="$td/input_method.txt"

  run_with_timeout 10 adb -s "$serial" shell dumpsys window </dev/null > "$win_dump" 2>/dev/null || win_rc=$?
  if [ "$win_rc" -ne 0 ]; then
    rm -rf "$td"
    echo "[android] search_y=${default_y} (ime_top=none, screen=${screen_w}x${screen_h}, dumpsys_window_rc=${win_rc})" >&2
    echo "$default_y"
    return 0
  fi

  if grep -q "InputMethod" "$win_dump" 2>/dev/null; then
    run_with_timeout 10 adb -s "$serial" shell dumpsys input_method </dev/null > "$im_dump" 2>/dev/null || im_rc=$?
    if [ "$im_rc" -ne 0 ]; then
      rm -rf "$td"
      echo "[android] search_y=${default_y} (ime_top=none, screen=${screen_w}x${screen_h}, dumpsys_im_rc=${im_rc})" >&2
      echo "$default_y"
      return 0
    fi
  fi

  parsed="$(run_py_engine android-search-y "$screen_w" "$screen_h" --window-dump "$win_dump" --im-dump "$im_dump" --density "$dpi" 2>/dev/null || true)"
  rm -rf "$td"

  y="$(printf '%s\n' "$parsed" | awk '{print $1}')"
  ime_top="$(printf '%s\n' "$parsed" | awk '{print $2}')"
  if ! [[ "$y" =~ ^[0-9]+$ ]] || [ "$y" -le 0 ] || [ "$y" -ge "$screen_h" ]; then
    y="$default_y"
    ime_top="none"
  fi
  [ -n "$ime_top" ] || ime_top="none"
  echo "[android] search_y=${y} (ime_top=${ime_top}, screen=${screen_w}x${screen_h})" >&2
  echo "$y"
}

android_clear_and_type_url() {
  local serial="$1"
  local x="$2"
  local y="$3"
  local url="$4"

  run_py_engine check-ascii-url "$url"
  run_with_timeout 15 adb -s "$serial" shell input tap "$x" "$y"
  sleep 0.6
  local attempt
  for attempt in 1 2; do
    run_with_timeout 15 adb -s "$serial" shell input keyevent KEYCODE_MOVE_END
    run_with_timeout 15 adb -s "$serial" shell input keycombination 113 29 >/dev/null 2>&1 || true
    run_with_timeout 15 adb -s "$serial" shell input keyevent KEYCODE_DEL
    sleep 0.2
    run_with_timeout 15 adb -s "$serial" shell input text "$url"
    sleep 0.4
    # Some native surfaces expose no editable accessibility node. Retry only
    # a confirmed mismatch, never a failed or incomplete hierarchy dump.
    if ! run_with_timeout 3 adb -s "$serial" shell -n -tt uiautomator dump /dev/tty 2>/dev/null |
      python3 -c '
import sys, xml.etree.ElementTree as ET
xml = sys.stdin.buffer.read().partition(b"</hierarchy>")
try:
    root = ET.fromstring(xml[0] + xml[1])
except ET.ParseError:
    sys.exit(1)
field = root.find(".//*[@class=\"android.widget.EditText\"][@focused=\"true\"]")
sys.exit(0 if field is not None and field.get("text", sys.argv[1]) != sys.argv[1] else 1)
' "$url"; then
      break
    fi
    if [ "$attempt" = 2 ]; then
      echo "ERROR: Android address field still differs from requested URL" >&2
      return 1
    fi
  done
  run_with_timeout 15 adb -s "$serial" shell input keyevent KEYCODE_ENTER
}

android_query_app_pid() {
  local serial="$1" app_id="$2" out cleaned
  if ! out="$(run_with_timeout 10 adb -s "$serial" shell "out=\$(pidof '$app_id' 2>/dev/null); rc=\$?; if [ \"\$rc\" -eq 0 ]; then printf '%s\n' \"\$out\"; elif [ \"\$rc\" -eq 1 ]; then echo __NO_PID__; else exit \"\$rc\"; fi" 2>/dev/null)"; then
    return 2
  fi
  cleaned="$(printf '%s' "$out" | tr -d '\r')"
  while [[ "$cleaned" == $'\n'* ]]; do cleaned="${cleaned#$'\n'}"; done
  while [[ "$cleaned" == *$'\n' ]]; do cleaned="${cleaned%$'\n'}"; done
  if [[ "$cleaned" =~ ^(__NO_PID__|[1-9][0-9]*)$ ]]; then
    printf '%s\n' "$cleaned"
    return 0
  fi
  return 2
}

android_pull_state_json() {
  local serial="$1"
  local app_id="$2"
  local dest="$3"
  local rel_path
  rel_path="$(run_with_timeout 15 adb -s "$serial" shell run-as "$app_id" find . -name mobile_state.json 2>/dev/null | tr -d '\r' | head -n 1 || true)"
  if [ -z "$rel_path" ]; then
    return 1
  fi
  if [[ "$rel_path" == *".."* ]] || ! printf '%s' "$rel_path" | grep -Eq '^[./A-Za-z0-9_-]+$'; then
    echo "FAIL: unsafe mobile_state.json relative path returned by run-as: '$rel_path'" >&2
    return 1
  fi
  if ! run_with_timeout 15 adb -s "$serial" shell run-as "$app_id" cat "$rel_path" > "$dest"; then
    return 1
  fi
  [ -s "$dest" ]
}

run_android_smoke() {
  [ -f "$APK_PATH" ] || { echo "ERROR: APK not found: $APK_PATH" >&2; exit 2; }
  validate_identifier "--app-id" "$ANDROID_APP_ID"
  if [ -n "$ANDROID_SERIAL" ]; then
    validate_emulator_serial "$ANDROID_SERIAL"
  fi
  command -v adb >/dev/null 2>&1 || { echo "ERROR: adb not found on PATH" >&2; exit 1; }
  mkdir -p "$OUT_DIR"

  local serial="$ANDROID_SERIAL"
  if [ -n "$serial" ]; then
    local explicit_port="${serial#emulator-}"
    if ! acquire_emu_lock "$explicit_port"; then
      echo "ERROR: emulator $serial is currently locked by another sim-smoke.sh run" >&2
      exit 1
    fi
    if ! adb devices | awk '$2=="device"{print $1}' | grep -qx "$serial"; then
      echo "ERROR: specified --serial $serial is not online" >&2
      exit 1
    fi
    echo "[android] reusing existing emulator $serial (exclusive lock acquired)"
  else
    command -v emulator >/dev/null 2>&1 || { echo "ERROR: emulator not found on PATH" >&2; exit 1; }
    acquire_free_emu_port
    local port="$PICKED_EMU_PORT"
    serial="emulator-${port}"
    local emu_log="$OUT_DIR/emulator-${ANDROID_AVD}.log"
    local emu_cmd=(emulator -avd "$ANDROID_AVD" -no-window -no-audio -no-boot-anim -no-snapshot -gpu host -port "$port")
    if [ "${#EMULATOR_EXTRA_ARGS[@]}" -gt 0 ]; then
      emu_cmd+=("${EMULATOR_EXTRA_ARGS[@]}")
    fi
    echo "[android] booting AVD '$ANDROID_AVD' on $serial (${emu_cmd[*]})..."
    "${emu_cmd[@]}" >"$emu_log" 2>&1 &
    STARTED_EMU_PID=$!
    STARTED_EMU_SERIAL="$serial"

    run_with_timeout 120 adb -s "$serial" wait-for-device
    assert_owned_emu_alive
    CONFIRMED_OWNED_EMU=1
    local booted="" i
    for i in $(seq 1 90); do
      assert_owned_emu_alive
      booted="$(run_with_timeout 10 adb -s "$serial" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r' || true)"
      if [ "$booted" = "1" ]; then break; fi
      sleep 2
    done
    if [ "$booted" != "1" ]; then
      echo "ERROR: Android emulator $serial did not finish booting within 180s" >&2
      tail -n 40 "$emu_log" >&2 || true
      exit 1
    fi
    sleep 3
  fi

  # 1. Mechanical WebView version gate (>= 133) BEFORE mutating any device state
  assert_owned_emu_alive
  local wv_dump="$OUT_DIR/webviewupdate.txt"
  run_with_timeout 20 adb -s "$serial" shell dumpsys webviewupdate > "$wv_dump"
  local wv_env
  wv_env="$(run_py_engine check-webview "$wv_dump")"
  echo "[android] WebView check:"
  printf '%s\n' "$wv_env"
  local wv_ver
  wv_ver="$(printf '%s\n' "$wv_env" | awk -F= '$1=="WEBVIEW_VERSION"{print $2}')"

  # Mark active serial only after WebView gate passes and device ownership is confirmed
  ANDROID_ACTIVE_SERIAL="$serial"

  # 2. Enforce pure ASCII IME before any input (saving previous IME settings for cleanup)
  android_enforce_ascii_ime "$serial"

  # 3. Start local deterministic smoke HTTPS server (ephemeral cert + WebView SPKI allowlist)
  #    and bind via adb reverse so targetSdk=35 default cleartext-traffic block is respected cleanly.
  TMP_WORK="$(mktemp -d "${TMPDIR:-/tmp}/zan-sim-smoke.XXXXXX")"
  local tls_cert="$TMP_WORK/smoke.crt"
  local tls_key="$TMP_WORK/smoke.key"
  run_with_timeout 20 openssl req -x509 -newkey rsa:2048 -nodes \
    -keyout "$tls_key" -out "$tls_cert" -days 1 \
    -subj "/CN=127.0.0.1" -addext "subjectAltName=IP:127.0.0.1,DNS:localhost" >/dev/null 2>&1
  local spki_hash
  spki_hash="$(openssl x509 -in "$tls_cert" -pubkey -noout | openssl pkey -pubin -outform der | openssl dgst -sha256 -binary | openssl base64 | tr -d '\r\n')"

  # Back up any existing webview-command-line before writing; mark dirty BEFORE write so partial failures restore cleanly
  local has_prev_wv
  has_prev_wv="$(run_with_timeout 10 adb -s "$serial" shell '[ -f /data/local/tmp/webview-command-line ] && echo YES || echo NO' | tr -d '\r')"
  if [ "$has_prev_wv" = "YES" ]; then
    PREV_WEBVIEW_CMDLINE_B64="$(run_with_timeout 10 adb -s "$serial" shell 'cat /data/local/tmp/webview-command-line' | base64 | tr -d '\r\n')"
    HAD_PREV_WEBVIEW_CMDLINE=1
  fi
  WROTE_WEBVIEW_CMDLINE=1
  run_with_timeout 15 adb -s "$serial" shell "printf '_ --ignore-certificate-errors-spki-list=%s\n' '$spki_hash' > /data/local/tmp/webview-command-line && chmod 644 /data/local/tmp/webview-command-line"

  start_smoke_server "127.0.0.1" "$tls_cert" "$tls_key"

  # Atomically bind adb reverse without hijacking an already-bound port
  run_with_timeout 15 adb -s "$serial" reverse --no-rebind "tcp:${SMOKE_PORT}" "tcp:${SMOKE_PORT}" >/dev/null
  CREATED_REVERSE_PORT="$SMOKE_PORT"

  local base_url="https://127.0.0.1:${SMOKE_PORT}"
  local url_a="${base_url}/page-a"
  local url_b="${base_url}/page-b"
  local url_incog="${base_url}/incognito"

  # 4. Compute dynamic coordinates from display size
  local wm_out screen_w screen_h
  wm_out="$(run_with_timeout 15 adb -s "$serial" shell wm size | tr -d '\r')"
  screen_w="$(printf '%s\n' "$wm_out" | awk -F'[ x]+' '/Physical size|Override size/{w=$(NF-1)} END{print w}')"
  screen_h="$(printf '%s\n' "$wm_out" | awk -F'[ x]+' '/Physical size|Override size/{h=$NF} END{print h}')"
  local screen_dpi
  screen_dpi="$(run_with_timeout 15 adb -s "$serial" shell wm density | tr -d '\r' | awk '/Physical density|Override density/{d=$NF} END{print d}')"
  echo "[android] display size: ${screen_w}x${screen_h} at ${screen_dpi:-unknown}dpi"

  # Family shell layout-derived coordinates (family_search / family_tray / family_spaces): the bar's `+` in the
  # middle of the foot on the page and on Spaces alike, the tabs key at its start, the search field at the head of
  # a panel standing on the keyboard.
  # Invar renders on a single SurfaceView without virtual a11y nodes, so targets are
  # derived from the Family shell proportions relative to display size; search_y adapts
  # dynamically to Android IME top when Gboard / soft keyboard is visible, and spaces_row_y
  # is sampled right before the Incognito switch gesture with bounded retry.
  local search_x search_y reading_bar_y tabs_btn_x fab_x fab_y
  local spaces_row_y spaces_swipe_start_x spaces_swipe_end_x incog_card_x
  search_x=$(( screen_w * 40 / 100 ))
  reading_bar_y=$(( screen_h * 943 / 1000 ))
  tabs_btn_x=$(( screen_w * 12 / 100 ))
  fab_x=$(( screen_w * 50 / 100 ))
  fab_y=$(( screen_h * 943 / 1000 ))
  spaces_swipe_start_x=$(( screen_w * 85 / 100 ))
  spaces_swipe_end_x=$(( screen_w * 15 / 100 ))
  incog_card_x=$(( screen_w * 82 / 100 ))

  # 5. Clear pre-boot OS logcat spam, clean install, clear app data, launch MainActivity
  assert_owned_emu_alive
  run_with_timeout 15 adb -s "$serial" logcat -c
  run_with_timeout 60 adb -s "$serial" install -r -g "$APK_PATH" >/dev/null
  assert_owned_emu_alive
  run_with_timeout 20 adb -s "$serial" shell pm clear "$ANDROID_APP_ID" >/dev/null
  run_with_timeout 20 adb -s "$serial" shell am start -W -n "${ANDROID_APP_ID}/dev.invar.MainActivity" >/dev/null
  sleep 3
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-01-launch.png"

  # 5b. Cold-start Settings Sync=Off UI assertion (tap [0] Spaces badge -> Settings gear -> verify Sync=Off -> Back -> + FAB)
  echo "[android] verifying cold-start Settings Sync=Off..."
  local eff_dpi="${screen_dpi:-420}"
  [[ "$eff_dpi" =~ ^[1-9][0-9]*$ ]] || eff_dpi=420
  local back_y
  back_y="$(android_spaces_row_y "$serial" "$screen_w" "$screen_h" "$screen_dpi")"
  local nav_top_y=$(( back_y + 10 * eff_dpi / 160 ))
  local spaces_badge_x=$(( screen_w * 905 / 1000 ))
  local settings_btn_x=$(( screen_w * 905 / 1000 ))
  local sync_cold_log="$OUT_DIR/android-coldstart-logcat.log"
  local sync_att sync_rc=1
  run_with_timeout 15 adb -s "$serial" shell input tap "$spaces_badge_x" "$nav_top_y"
  sleep 1.0
  for sync_att in 1 2 3; do
    run_with_timeout 15 adb -s "$serial" shell input tap "$settings_btn_x" "$reading_bar_y"
    sleep 1.2
    run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-01b-settings-sync-off.png"
    if ! capture_android_logcat "$serial" "$sync_cold_log" 25; then
      echo "FAIL: failed to collect Android cold-start logcat for Sync=Off check" >&2
      exit 1
    fi
    set +e
    run_py_engine verify-sync-off "$OUT_DIR/android-01b-settings-sync-off.png" "$sync_cold_log"
    sync_rc=$?
    set -e
    if [ "$sync_rc" -eq 0 ]; then
      break
    fi
    if [ "$sync_rc" -eq 20 ] && [ "$sync_att" -lt 3 ]; then
      cp -f "$OUT_DIR/android-01b-settings-sync-off.png" "$OUT_DIR/android-01b-settings-sync-off.attempt-${sync_att}.png" || {
        echo "FAIL: failed to preserve attempt artifact $OUT_DIR/android-01b-settings-sync-off.png -> $OUT_DIR/android-01b-settings-sync-off.attempt-${sync_att}.png" >&2
        exit 1
      }
      cp -f "$sync_cold_log" "$OUT_DIR/android-coldstart-logcat.attempt-${sync_att}.log" || {
        echo "FAIL: failed to preserve attempt artifact $sync_cold_log -> $OUT_DIR/android-coldstart-logcat.attempt-${sync_att}.log" >&2
        exit 1
      }
      echo "[android] Settings screen not yet open (attempt ${sync_att}/3), retrying Settings gear tap..." >&2
      sleep 0.8
      continue
    fi
    exit "$sync_rc"
  done
  local back_x=$(( screen_w * 8 / 100 ))
  run_with_timeout 15 adb -s "$serial" shell input tap "$back_x" "$nav_top_y"
  sleep 0.9
  run_with_timeout 15 adb -s "$serial" shell input tap "$fab_x" "$fab_y"
  sleep 1.5

  # 6. Open Page A in normal tab 1
  local pre_page_a_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_page_a_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  echo "[android] opening Page A: $url_a"
  search_y="$(android_search_field_y "$serial" "$screen_w" "$screen_h" "$screen_dpi")"
  android_clear_and_type_url "$serial" "$search_x" "$search_y" "$url_a"
  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_page_a_lines" "/page-a" \
    --timeout 15 --poll-ms 250 \
    --pid-check adb -s "$serial" shell pidof "$ANDROID_APP_ID"
  sleep 1
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-02-page-a.png"

  # 6b. Scroll Page A to bottom, wait boundedly for yellow target to cover tap point, then verify tap
  echo "[android] verifying Page A last-line visibility & tap above floating bottom bar..."
  local swipe_x=$(( screen_w / 2 ))
  local swipe_y1=$(( screen_h * 75 / 100 ))
  local swipe_y2=$(( screen_h * 18 / 100 ))
  local bottom_tap_y=$(( screen_h - 86 * eff_dpi / 160 ))
  for _ in 1 2 3 4; do
    run_with_timeout 15 adb -s "$serial" shell input swipe "$swipe_x" "$swipe_y1" "$swipe_x" "$swipe_y2" 180
    sleep 0.4
  done
  sleep 0.6
  local bottom_att bottom_painted=0
  for bottom_att in $(seq 1 8); do
    run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-02a-page-a-bottom.png"
    if run_py_engine verify-bottom-line-visible "$OUT_DIR/android-02a-page-a-bottom.png" "$swipe_x" "$bottom_tap_y" "$screen_w" "$screen_h"; then
      bottom_painted=1
      break
    fi
    if [ "$bottom_att" -lt 8 ]; then
      cp -f "$OUT_DIR/android-02a-page-a-bottom.png" "$OUT_DIR/android-02a-page-a-bottom.attempt-${bottom_att}.png" || {
        echo "FAIL: failed to preserve attempt artifact $OUT_DIR/android-02a-page-a-bottom.png -> $OUT_DIR/android-02a-page-a-bottom.attempt-${bottom_att}.png" >&2
        exit 1
      }
      run_with_timeout 15 adb -s "$serial" shell input swipe "$swipe_x" "$swipe_y1" "$swipe_x" "$swipe_y2" 180
      sleep 0.6
    fi
  done
  if [ "$bottom_painted" -ne 1 ]; then
    run_py_engine verify-bottom-line-visible "$OUT_DIR/android-02a-page-a-bottom.png" "$swipe_x" "$bottom_tap_y" "$screen_w" "$screen_h"
  fi
  local pre_bottom_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_bottom_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  echo "[android] tapping Page A bottom target at (${swipe_x}, ${bottom_tap_y})"
  run_with_timeout 15 adb -s "$serial" shell input tap "$swipe_x" "$bottom_tap_y"
  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_bottom_lines" "/page-a-bottom-hit" \
    --timeout 10 --poll-ms 200 \
    --pid-check adb -s "$serial" shell pidof "$ANDROID_APP_ID"
  sleep 0.6
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-02b-page-a-bottom-tapped.png"
  run_py_engine verify-bottom-line-tap "$OUT_DIR/android-02a-page-a-bottom.png" "$OUT_DIR/android-02b-page-a-bottom-tapped.png" "$OUT_DIR/smoke-server.log" "$pre_bottom_lines"
  # Unfold bottom bar by swiping down slightly so tabs button is exposed
  run_with_timeout 15 adb -s "$serial" shell input swipe "$swipe_x" $(( screen_h * 35 / 100 )) "$swipe_x" $(( screen_h * 75 / 100 )) 300
  sleep 0.9

  # 7. Reading bar tab-count -> Spaces -> New Tab FAB -> open Page B in normal tab 2
  echo "[android] opening new normal tab for Page B: $url_b"
  run_with_timeout 15 adb -s "$serial" shell input tap "$tabs_btn_x" "$reading_bar_y"
  sleep 1.2
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-03-tabs.png"
  run_with_timeout 15 adb -s "$serial" shell input tap "$fab_x" "$fab_y"
  sleep 1.5
  local pre_page_b_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_page_b_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  search_y="$(android_search_field_y "$serial" "$screen_w" "$screen_h" "$screen_dpi")"
  android_clear_and_type_url "$serial" "$search_x" "$search_y" "$url_b"
  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_page_b_lines" "/page-b" \
    --timeout 15 --poll-ms 250 \
    --pid-check adb -s "$serial" shell pidof "$ANDROID_APP_ID"
  sleep 1
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-04-page-b.png"

  # 8. Reading bar tab-count -> Spaces -> re-sample primary safe-top/cutout -> swipe to Incognito Space -> verify switch -> New Tab FAB -> open Incognito page
  local pre_incog_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_incog_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  echo "[android] opening Private tab: $url_incog"
  run_with_timeout 15 adb -s "$serial" shell input tap "$tabs_btn_x" "$reading_bar_y"
  sleep 1.2
  local before_incog_png="$OUT_DIR/android-05a-spaces-before-incognito.png"
  local after_incog_png="$OUT_DIR/android-05b-spaces-after-incognito.png"
  local before_incog_state="$OUT_DIR/mobile_state.before-incognito.json"
  local after_incog_state="$OUT_DIR/mobile_state.after-incognito-switch.json"
  local before_incog_focus="$OUT_DIR/android-05a-focus.txt"
  local after_incog_focus="$OUT_DIR/android-05b-focus.txt"
  run_with_timeout 15 adb -s "$serial" shell dumpsys window </dev/null > "$before_incog_focus" 2>/dev/null || : > "$before_incog_focus"
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$before_incog_png"
  local st_try pulled_before=0
  for st_try in 1 2 3 4; do
    if android_pull_state_json "$serial" "$ANDROID_APP_ID" "$before_incog_state"; then
      pulled_before=1
      break
    fi
    sleep 0.4
  done
  if [ "$pulled_before" -ne 1 ]; then
    echo "FAIL [env-not-ready]: could not read mobile_state.json before Incognito switch — aborting before /incognito navigation" >&2
    exit 1
  fi
  spaces_row_y="$(android_spaces_row_y "$serial" "$screen_w" "$screen_h" "$screen_dpi")"
  echo "[android] incognito switch gesture: swipe=(${spaces_swipe_start_x},${spaces_row_y})->(${spaces_swipe_end_x},${spaces_row_y}), tap=(${incog_card_x},${spaces_row_y})"
  run_with_timeout 15 adb -s "$serial" shell input swipe "$spaces_swipe_start_x" "$spaces_row_y" "$spaces_swipe_end_x" "$spaces_row_y" 300
  sleep 0.8
  run_with_timeout 15 adb -s "$serial" shell input tap "$incog_card_x" "$spaces_row_y"
  sleep 1.0
  local incog_pid
  incog_pid="$(run_with_timeout 10 adb -s "$serial" shell pidof "$ANDROID_APP_ID" 2>/dev/null | tr -d '\r' || true)"
  if [ -z "$incog_pid" ]; then
    echo "FAIL [env-not-ready]: $ANDROID_APP_ID exited during Incognito Space switch" >&2
    exit 1
  fi
  run_with_timeout 15 adb -s "$serial" shell dumpsys window </dev/null > "$after_incog_focus" 2>/dev/null || : > "$after_incog_focus"
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$after_incog_png"
  local pulled_after=0
  for st_try in 1 2 3 4; do
    if android_pull_state_json "$serial" "$ANDROID_APP_ID" "$after_incog_state"; then
      pulled_after=1
      break
    fi
    sleep 0.4
  done
  if [ "$pulled_after" -ne 1 ]; then
    echo "FAIL [env-not-ready]: could not read mobile_state.json after Incognito switch — aborting before /incognito navigation" >&2
    exit 1
  fi
  run_py_engine verify-incognito-switch "$before_incog_png" "$after_incog_png" \
    --spaces-row-y "$spaces_row_y" \
    --before-state "$before_incog_state" \
    --after-state "$after_incog_state" \
    --before-focus "$before_incog_focus" \
    --after-focus "$after_incog_focus" \
    --app-id "$ANDROID_APP_ID"
  run_with_timeout 15 adb -s "$serial" shell input tap "$fab_x" "$fab_y"
  sleep 1.5
  search_y="$(android_search_field_y "$serial" "$screen_w" "$screen_h" "$screen_dpi")"
  android_clear_and_type_url "$serial" "$search_x" "$search_y" "$url_incog"
  # Mechanically prove /incognito actually loaded with HTTP 200 before testing zero-leak!
  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_incog_lines" "/incognito" \
    --timeout 15 --poll-ms 250 \
    --pid-check adb -s "$serial" shell pidof "$ANDROID_APP_ID"
  sleep 1
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-05-incognito.png"

  # 9. Cold kill app and extract mobile_state.json + logcat
  echo "[android] cold-killing $ANDROID_APP_ID..."
  run_with_timeout 20 adb -s "$serial" shell am force-stop "$ANDROID_APP_ID"
  sleep 1.5

  local state_file="$OUT_DIR/mobile_state.json"
  local log_file="$OUT_DIR/android-logcat.log"
  capture_android_logcat "$serial" "$log_file" 25

  if ! android_pull_state_json "$serial" "$ANDROID_APP_ID" "$state_file"; then
    echo "FAIL: could not extract mobile_state.json via run-as $ANDROID_APP_ID" >&2
    exit 1
  fi
  echo "[android] extracted mobile_state.json:"
  cat "$state_file"
  echo ""

  # 10. Mechanical assertions on cold-killed state + logcat + WebView version
  run_py_engine verify android "$state_file" "$log_file" "$wv_ver" \
    --app-id "$ANDROID_APP_ID" \
    "${url_a}::${PAGE_A_TITLE}" \
    "${url_b}::${PAGE_B_TITLE}" \
    --forbid "/incognito" "${INCOG_TITLE}" "zan-incognito"
  run_py_engine verify-sync-off "$OUT_DIR/android-01b-settings-sync-off.png" "$log_file" --state "$state_file"

  # 11. Cold relaunch and verify live HTTP 200 reload + fresh post-relaunch mobile_state.json + logcat
  local pre_relaunch_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_relaunch_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  echo "[android] cold-relaunching $ANDROID_APP_ID..."
  run_with_timeout 15 adb -s "$serial" logcat -c
  local launch_start_mono
  launch_start_mono="$(run_py_engine mono-now)"
  run_with_timeout 20 adb -s "$serial" shell am start -W -n "${ANDROID_APP_ID}/dev.invar.MainActivity" >/dev/null

  local relaunch_pid relaunch_log="$OUT_DIR/android-relaunch-logcat.log"
  local relaunch_state="$OUT_DIR/mobile_state.after-relaunch.json"
  relaunch_pid="$(run_with_timeout 10 adb -s "$serial" shell pidof "$ANDROID_APP_ID" 2>/dev/null | tr -d '\r' || true)"
  if [ -z "$relaunch_pid" ]; then
    capture_android_logcat "$serial" "$relaunch_log" 20 >/dev/null || true
    echo "FAIL: $ANDROID_APP_ID is not running after cold relaunch" >&2
    exit 1
  fi
  if ! run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_relaunch_lines" "/page-b" \
    --start-mono "$launch_start_mono" \
    --timeout 15 --poll-ms 250 \
    --pid-check adb -s "$serial" shell pidof "$ANDROID_APP_ID" | tee "$OUT_DIR/relaunch.txt"; then
    run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-06-after-relaunch.png" 2>/dev/null || true
    capture_android_logcat "$serial" "$relaunch_log" 20 >/dev/null || true
    exit 1
  fi
  # Poll up to ~10s after HTTP 200 until WebView paints Page B green content (reject persistent white/blank screen).
  local paint_try paint_ok=0
  for paint_try in $(seq 1 20); do
    run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-06-after-relaunch.png"
    if run_py_engine verify-relaunch-paint "$OUT_DIR/android-06-after-relaunch.png"; then
      paint_ok=1
      break
    fi
    if [ "$paint_try" -lt 20 ]; then
      cp -f "$OUT_DIR/android-06-after-relaunch.png" "$OUT_DIR/android-06-after-relaunch.attempt-${paint_try}.png" || {
        echo "FAIL: failed to preserve attempt artifact $OUT_DIR/android-06-after-relaunch.png -> $OUT_DIR/android-06-after-relaunch.attempt-${paint_try}.png" >&2
        exit 1
      }
      sleep 0.5
    fi
  done
  if [ "$paint_ok" -ne 1 ]; then
    run_py_engine verify-relaunch-paint "$OUT_DIR/android-06-after-relaunch.png"
  fi
  capture_android_logcat "$serial" "$relaunch_log" 25
  relaunch_pid="$(run_with_timeout 10 adb -s "$serial" shell pidof "$ANDROID_APP_ID" 2>/dev/null | tr -d '\r' || true)"
  if [ -z "$relaunch_pid" ]; then
    echo "FAIL: $ANDROID_APP_ID is not running after cold relaunch" >&2
    exit 1
  fi
  if ! android_pull_state_json "$serial" "$ANDROID_APP_ID" "$relaunch_state"; then
    echo "FAIL: could not extract post-relaunch mobile_state.json via run-as $ANDROID_APP_ID" >&2
    exit 1
  fi
  run_py_engine verify android "$relaunch_state" "$relaunch_log" "$wv_ver" \
    --app-id "$ANDROID_APP_ID" \
    "${url_a}::${PAGE_A_TITLE}" \
    "${url_b}::${PAGE_B_TITLE}" \
    --forbid "/incognito" "${INCOG_TITLE}" "zan-incognito"
  run_py_engine verify-sync-off "$OUT_DIR/android-01b-settings-sync-off.png" "$relaunch_log" --state "$relaunch_state"

  # 12. Open To = Spaces cold-start check (Spaces -> Settings -> Open To -> Spaces -> cold-kill -> cold-relaunch)
  echo "[android] verifying Open To = Spaces cold-start..."
  run_with_timeout 15 adb -s "$serial" logcat -c
  run_with_timeout 15 adb -s "$serial" shell input tap "$tabs_btn_x" "$reading_bar_y"
  sleep 1.0
  local dod3_settings_png="$OUT_DIR/android-07a-settings.png"
  local dod3_open_to_png="$OUT_DIR/android-07b-open-to.png"
  local dod3_open_to_xy="" dod3_spaces_xy="" dod3_att dod3_rc=1
  for dod3_att in 1 2 3; do
    run_with_timeout 15 adb -s "$serial" shell input tap "$settings_btn_x" "$reading_bar_y"
    sleep 1.2
    run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$dod3_settings_png"
    set +e
    dod3_open_to_xy="$(run_py_engine find-ocr-tap "$dod3_settings_png" "$screen_w" "$screen_h" '^open\s+to\b' --require-row '\bsettings\b')"
    dod3_rc=$?
    set -e
    if [ "$dod3_rc" -eq 0 ] && [ -n "$dod3_open_to_xy" ]; then
      break
    fi
    if [ "$dod3_rc" -eq 20 ] && [ "$dod3_att" -lt 3 ]; then
      cp -f "$dod3_settings_png" "$OUT_DIR/android-07a-settings.attempt-${dod3_att}.png" || {
        echo "FAIL: failed to preserve attempt artifact $dod3_settings_png" >&2
        exit 1
      }
      sleep 0.8
      continue
    fi
    exit "${dod3_rc:-1}"
  done
  [ -n "$dod3_open_to_xy" ] || { echo "FAIL: Open To row coordinates missing on Android" >&2; exit 1; }
  local open_to_x open_to_y
  read -r open_to_x open_to_y <<< "$dod3_open_to_xy"
  dod3_rc=1
  for dod3_att in 1 2; do
    run_with_timeout 15 adb -s "$serial" shell input tap "$open_to_x" "$open_to_y"
    sleep 1.0
    run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$dod3_open_to_png"
    set +e
    dod3_spaces_xy="$(run_py_engine find-open-to-spaces-tap "$dod3_open_to_png" "$screen_w" "$screen_h")"
    dod3_rc=$?
    set -e
    if [ "$dod3_rc" -eq 0 ] && [ -n "$dod3_spaces_xy" ]; then
      break
    fi
    if [ "$dod3_rc" -eq 20 ] && [ "$dod3_att" -lt 2 ]; then
      cp -f "$dod3_open_to_png" "$OUT_DIR/android-07b-open-to.attempt-${dod3_att}.png" || {
        echo "FAIL: failed to preserve attempt artifact $dod3_open_to_png" >&2
        exit 1
      }
      sleep 0.8
      continue
    fi
    exit "${dod3_rc:-1}"
  done
  [ -n "$dod3_spaces_xy" ] || { echo "FAIL: Spaces option coordinates missing on Android" >&2; exit 1; }
  local spaces_opt_x spaces_opt_y
  read -r spaces_opt_x spaces_opt_y <<< "$dod3_spaces_xy"
  run_with_timeout 15 adb -s "$serial" shell input tap "$spaces_opt_x" "$spaces_opt_y"
  sleep 1.0
  local dod3_state="$OUT_DIR/mobile_state.open-to-spaces.json"
  local dod3_state_ok=0
  for dod3_att in $(seq 1 10); do
    if android_pull_state_json "$serial" "$ANDROID_APP_ID" "$dod3_state" && run_py_engine check-open-to "$dod3_state" spaces; then
      dod3_state_ok=1
      break
    fi
    sleep 0.5
  done
  if [ "$dod3_state_ok" -ne 1 ]; then
    echo "FAIL: mobile_state.json did not persist open_to=spaces on Android" >&2
    exit 1
  fi
  local dod3_old_pid=""
  if ! dod3_old_pid="$(android_query_app_pid "$serial" "$ANDROID_APP_ID")" || ! [[ "$dod3_old_pid" =~ ^[1-9][0-9]*$ ]]; then
    echo "FAIL: $ANDROID_APP_ID is not running with a valid numeric PID before Open To = Spaces cold-kill (got '${dod3_old_pid}')" >&2
    exit 1
  fi
  local pre_dod3_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_dod3_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  run_with_timeout 15 adb -s "$serial" shell am force-stop "$ANDROID_APP_ID"
  local dod3_dead=0 dod3_cur_pid="" dod3_q_rc=2
  for dod3_att in $(seq 1 20); do
    set +e
    dod3_cur_pid="$(android_query_app_pid "$serial" "$ANDROID_APP_ID")"
    dod3_q_rc=$?
    set -e
    if [ "$dod3_q_rc" -eq 0 ] && [ "$dod3_cur_pid" = "__NO_PID__" ]; then
      dod3_dead=1
      break
    fi
    sleep 0.25
  done
  if [ "$dod3_dead" -ne 1 ]; then
    echo "FAIL: $ANDROID_APP_ID (old_pid=$dod3_old_pid) did not confirm exit after force-stop (rc=$dod3_q_rc, got='${dod3_cur_pid}')" >&2
    exit 1
  fi
  local dod3_launch_mono
  dod3_launch_mono="$(run_py_engine mono-now)"
  run_with_timeout 20 adb -s "$serial" shell am start -W -n "${ANDROID_APP_ID}/dev.invar.MainActivity" >/dev/null
  local dod3_log="$OUT_DIR/android-open-to-spaces-logcat.log"
  local dod3_pid=""
  if ! dod3_pid="$(android_query_app_pid "$serial" "$ANDROID_APP_ID")" || ! [[ "$dod3_pid" =~ ^[1-9][0-9]*$ ]] || [ "$dod3_pid" = "$dod3_old_pid" ]; then
    capture_android_logcat "$serial" "$dod3_log" 20 >/dev/null || true
    echo "FAIL: Android Open To = Spaces relaunch did not start a new numeric PID (old_pid=$dod3_old_pid, new_pid='${dod3_pid}')" >&2
    exit 1
  fi
  local dod3_paint_try dod3_screen_ok=0 dod3_screen_rc=1
  for dod3_paint_try in $(seq 1 20); do
    run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-07-open-to-spaces.png"
    set +e
    run_py_engine verify-open-to-spaces-screen "$OUT_DIR/android-07-open-to-spaces.png" "$PAGE_A_TITLE" "$PAGE_B_TITLE"
    dod3_screen_rc=$?
    set -e
    if [ "$dod3_screen_rc" -eq 0 ]; then
      dod3_screen_ok=1
      break
    fi
    cp -f "$OUT_DIR/android-07-open-to-spaces.png" "$OUT_DIR/android-07-open-to-spaces.attempt-${dod3_paint_try}.png" || {
      echo "FAIL: failed to preserve attempt artifact $OUT_DIR/android-07-open-to-spaces.png" >&2
      exit 1
    }
    if [ "$dod3_paint_try" -lt 20 ]; then
      sleep 0.5
    fi
  done
  run_py_engine sleep-until-elapsed "$dod3_launch_mono" 5.0
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-07-open-to-spaces.png"
  if ! capture_android_logcat "$serial" "$dod3_log" 25; then
    echo "FAIL: failed to collect Android logcat after Open To = Spaces cold relaunch" >&2
    exit 1
  fi
  local dod3_alive_pid=""
  if ! dod3_alive_pid="$(android_query_app_pid "$serial" "$ANDROID_APP_ID")" || [ "$dod3_alive_pid" != "$dod3_pid" ]; then
    echo "FAIL: $ANDROID_APP_ID is not running as expected pid=$dod3_pid after Open To = Spaces cold relaunch (got '${dod3_alive_pid}')" >&2
    exit 1
  fi
  if [ "$dod3_screen_ok" -ne 1 ]; then
    run_py_engine verify-open-to-spaces-screen "$OUT_DIR/android-07-open-to-spaces.png" "$PAGE_A_TITLE" "$PAGE_B_TITLE"
  fi
  run_py_engine verify-open-to-spaces android "$dod3_state" "$dod3_log" "$OUT_DIR/smoke-server.log" "$pre_dod3_lines" "$OUT_DIR/android-07-open-to-spaces.png" "$wv_ver" \
    --app-id "$ANDROID_APP_ID" \
    "${url_a}::${PAGE_A_TITLE}" \
    "${url_b}::${PAGE_B_TITLE}" \
    --forbid "/incognito" "${INCOG_TITLE}" "zan-incognito"
  run_py_engine verify-required-artifacts android "$OUT_DIR"

  echo "[android] PASS: Android smoke + cold-kill restore verified (pid=$dod3_pid, old_pid=$dod3_old_pid, WebView=$wv_ver)"
}

# --- iOS Simulator Flow ---

resolve_axe_bin() {
  if command -v axe >/dev/null 2>&1; then
    command -v axe
  elif [ -x "/opt/homebrew/bin/axe" ]; then
    echo "/opt/homebrew/bin/axe"
  else
    echo ""
  fi
}

create_ephemeral_ios_sim() {
  local spec dev_type runtime udid
  spec="$(python3 - <<'PY'
import json, subprocess, sys
dt_data = json.loads(subprocess.check_output(["xcrun", "simctl", "list", "devicetypes", "-j"], timeout=15))
rt_data = json.loads(subprocess.check_output(["xcrun", "simctl", "list", "runtimes", "available", "-j"], timeout=15))

iphones = [d for d in dt_data.get("devicetypes", []) if "iPhone" in d.get("name", "")]
if not iphones:
    sys.stderr.write("ERROR: no iPhone Simulator device types available\n")
    sys.exit(1)
iphones.sort(key=lambda d: (0 if d.get("name") == "iPhone 18 Pro" else 1 if "iPhone 17" in d.get("name", "") else 2, d.get("name", "")))
dev_type = iphones[0]["identifier"]

ios_rts = [r for r in rt_data.get("runtimes", []) if r.get("isAvailable", True) and "iOS" in r.get("name", "")]
if not ios_rts:
    sys.stderr.write("ERROR: no available iOS Simulator runtimes found\n")
    sys.exit(1)
def ver_key(r):
    parts = [int(p) for p in str(r.get("version", "0")).split(".") if p.isdigit()]
    return tuple(parts)
ios_rts.sort(key=ver_key, reverse=True)
runtime = ios_rts[0]["identifier"]
print(f"{dev_type}\t{runtime}")
PY
)"
  dev_type="$(printf '%s\n' "$spec" | awk -F'\t' '{print $1}')"
  runtime="$(printf '%s\n' "$spec" | awk -F'\t' '{print $2}')"
  udid="$(run_with_timeout 30 xcrun simctl create "zan-sim-smoke-$$" "$dev_type" "$runtime" | tr -d '[:space:]')"
  if [ -z "$udid" ]; then
    echo "ERROR: failed to create ephemeral iOS simulator ($dev_type / $runtime)" >&2
    exit 1
  fi
  CREATED_IOS_UDID="$udid"
  # Disable iOS software keyboard autocorrection/predictions before boot so axe
  # never has "http://" rewritten to "get://" or "hot://" on ephemeral devices.
  disable_ios_sim_keyboard_autocorrect "$HOME/Library/Developer/CoreSimulator/Devices/$udid/data/Library/Preferences/com.apple.Preferences.plist"
}

disable_ios_sim_keyboard_autocorrect() {
  local plist_path="$1"
  python3 - "$plist_path" <<'PYPREF'
import os, plistlib, sys
path = sys.argv[1]
parent = os.path.dirname(path)
if parent:
    os.makedirs(parent, exist_ok=True)
data = {}
if os.path.exists(path):
    try:
        with open(path, "rb") as f:
            loaded = plistlib.load(f)
    except Exception as exc:
        sys.stderr.write(f"ERROR: failed to parse existing iOS simulator preferences plist {path}: {exc}\n")
        sys.exit(1)
    if not isinstance(loaded, dict):
        sys.stderr.write(f"ERROR: existing iOS simulator preferences plist {path} root must be a dict\n")
        sys.exit(1)
    data = loaded
for k in (
    "KeyboardAutocorrection",
    "KeyboardPrediction",
    "KeyboardCheckSpelling",
    "KeyboardAutoCapitalization",
    "KeyboardSmartQuotes",
    "KeyboardSmartDashes",
    "KeyboardPeriodShortcut",
):
    data[k] = False
with open(path, "wb") as f:
    plistlib.dump(data, f, fmt=plistlib.FMT_BINARY)
PYPREF
}

android_spaces_row_y() {
  local serial="$1"
  local screen_w="$2"
  local screen_h="$3"
  local dpi="${4:-}"
  [[ "$dpi" =~ ^[1-9][0-9]*$ ]] || dpi=$(( (screen_w < screen_h ? screen_w : screen_h) * 160 / 411 ))
  local max_attempts="${ANDROID_INSETS_MAX_ATTEMPTS:-6}"
  local retry_sleep="${ANDROID_INSETS_RETRY_SLEEP:-0.5}"
  [[ "$max_attempts" =~ ^[1-9][0-9]*$ ]] || max_attempts=6

  local td attempt detail y="" safe_top="" source="none" trusted="0" has_win_cutout="0" excerpt=""
  local win_rc=0 disp_rc=0
  td="$(mktemp -d "${TMPDIR:-/tmp}/zan-android-row.XXXXXX")"
  for attempt in $(seq 1 "$max_attempts"); do
    win_rc=0
    disp_rc=0
    # Collect both dumpsys window and dumpsys display (primary DisplayDeviceInfo cutout fallback);
    # a dump that fails is discarded so partial stdout never skews the safe-top inset.
    run_with_timeout 15 adb -s "$serial" shell dumpsys window </dev/null > "$td/window.txt" 2>/dev/null || { win_rc=$?; : > "$td/window.txt"; }
    run_with_timeout 15 adb -s "$serial" shell dumpsys display </dev/null > "$td/display.txt" 2>/dev/null || { disp_rc=$?; : > "$td/display.txt"; }
    detail="$(run_py_engine android-spaces-y "$screen_w" "$screen_h" "$td/window.txt" "$dpi" "$td/display.txt" --detail)"
    IFS=$'\t' read -r y safe_top source trusted has_win_cutout excerpt <<< "$detail"
    # If dumpsys display failed and window did not already expose an explicit display cutout,
    # treat the sample as incomplete and retry rather than risking a missed primary cutout.
    if [ "$trusted" = "1" ] && [ "$disp_rc" -ne 0 ] && [ "$has_win_cutout" != "1" ]; then
      trusted="0"
      excerpt="incomplete dumpsys display (disp_rc=${disp_rc}) without window cutout; ${excerpt}"
    fi
    if [ "$trusted" = "1" ]; then
      rm -rf "$td"
      echo "[android] spaces_row_y=${y} (safe_top=${safe_top}, source=${source}, attempt=${attempt}/${max_attempts}, screen=${screen_w}x${screen_h}, dpi=${dpi}, win_rc=${win_rc}, disp_rc=${disp_rc}, excerpt=${excerpt})" >&2
      echo "$y"
      return 0
    fi
    echo "[android] spaces_row_y attempt ${attempt}/${max_attempts} untrusted (source=${source}, fallback_y=${y}, win_rc=${win_rc}, disp_rc=${disp_rc}, excerpt=${excerpt})" >&2
    if [ "$attempt" -lt "$max_attempts" ] && [ "$retry_sleep" != "0" ]; then
      sleep "$retry_sleep"
    fi
  done
  rm -rf "$td"
  echo "FAIL [env-not-ready]: Android primary display safe-top/cutout unavailable after ${max_attempts} attempts (source=${source}, screen=${screen_w}x${screen_h}, dpi=${dpi}, win_rc=${win_rc}, disp_rc=${disp_rc}, excerpt=${excerpt}); refusing untrusted fallback y=${y} (environment/gesture readiness failure, not a product incognito leak)" >&2
  return 1
}

ios_search_field_y() {
  local axe_bin="$1"
  local udid="$2"
  local ios_h="$3"
  # (no keyboard: the panel stands on the screen's foot, its field's middle 262pt over it)
  local default_y=$(( ios_h - 262 ))
  local kb_y
  kb_y="$(run_with_timeout 10 "$axe_bin" describe-ui --udid "$udid" 2>/dev/null | python3 -c '
import json, sys
ios_h = float(sys.argv[1])
try:
    data = json.load(sys.stdin)
except Exception:
    sys.exit(0)
min_y = None
def walk(node):
    global min_y
    if isinstance(node, list):
        for x in node:
            walk(x)
        return
    if not isinstance(node, dict):
        return
    lbl = node.get("AXLabel") or node.get("label") or ""
    frame = node.get("frame") or {}
    y = frame.get("y")
    h = frame.get("height")
    if (lbl in ("Typing Predictions", "q", "space", "search") and isinstance(y, (int, float))
            and isinstance(h, (int, float)) and h > 0 and y >= ios_h * 0.45):
        if min_y is None or y < min_y:
            min_y = y
    for c in node.get("children") or []:
        walk(c)
walk(data)
if min_y is not None:
    print(int(round(min_y - 262.0)))
' "$ios_h" || true)"
  if [[ "$kb_y" =~ ^[0-9]+$ ]] && [ "$kb_y" -gt 100 ] && [ "$kb_y" -lt "$ios_h" ]; then
    echo "$kb_y"
  else
    echo "$default_y"
  fi
}

ios_type_url_with_axe() {
  local axe_bin="$1"
  local udid="$2"
  local x="$3"
  local y="$4"
  local url="$5"

  run_py_engine check-ascii-url "$url"
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$x" -y "$y" >/dev/null
  sleep 0.5
  run_with_timeout 15 "$axe_bin" type --udid "$udid" "$url" >/dev/null
  sleep 0.4
  # HID keycode 40 = Return/Enter
  run_with_timeout 15 "$axe_bin" key --udid "$udid" 40 >/dev/null
}

run_ios_smoke() {
  [ -d "$APP_PATH" ] || { echo "ERROR: iOS .app bundle not found: $APP_PATH" >&2; exit 2; }
  validate_identifier "--bundle-id" "$IOS_BUNDLE_ID"
  command -v xcrun >/dev/null 2>&1 || { echo "ERROR: xcrun not found on PATH" >&2; exit 1; }
  local axe_bin
  axe_bin="$(resolve_axe_bin)"
  if [ -z "$axe_bin" ]; then
    echo "ERROR: 'axe' CLI not found on PATH (required for headless iOS Simulator UI driving)" >&2
    exit 1
  fi
  mkdir -p "$OUT_DIR"

  local udid
  if [ -n "$IOS_UDID" ]; then
    udid="$IOS_UDID"
    local state
    state="$(xcrun simctl list devices | grep "$udid" | head -n 1 || true)"
    if [ -z "$state" ]; then
      echo "ERROR: specified --udid $udid not found in xcrun simctl list devices" >&2
      exit 1
    fi
    if [[ "$state" != *"(Booted)"* ]]; then
      echo "[ios] booting explicitly requested simulator $udid (will not shut down or delete on exit)..."
      run_with_timeout 90 xcrun simctl boot "$udid"
      run_with_timeout 90 xcrun simctl bootstatus "$udid" -b >/dev/null
      sleep 2
    else
      echo "[ios] reusing explicitly requested simulator $udid"
    fi
  else
    create_ephemeral_ios_sim
    udid="$CREATED_IOS_UDID"
    echo "[ios] booting ephemeral isolated simulator $udid..."
    run_with_timeout 90 xcrun simctl boot "$udid"
    run_with_timeout 90 xcrun simctl bootstatus "$udid" -b >/dev/null
    sleep 2
  fi

  IOS_ACTIVE_UDID="$udid"

  start_smoke_server "127.0.0.1"
  local base_url="http://127.0.0.1:${SMOKE_PORT}"
  local url_a="${base_url}/page-a"
  local url_b="${base_url}/page-b"
  local url_incog="${base_url}/incognito"

  # Fresh install to guarantee clean container state
  run_with_timeout 30 xcrun simctl terminate "$udid" "$IOS_BUNDLE_ID" >/dev/null 2>&1 || true
  run_with_timeout 30 xcrun simctl uninstall "$udid" "$IOS_BUNDLE_ID" >/dev/null 2>&1 || true
  run_with_timeout 60 xcrun simctl install "$udid" "$APP_PATH"

  local start_ts
  start_ts="$(date -u '+%Y-%m-%d %H:%M:%S+0000')"
  IOS_LOG_START_TS="$start_ts"

  # Launch app
  echo "[ios] launching $IOS_BUNDLE_ID on $udid..."
  local launch_out launch_pid
  launch_out="$(run_with_timeout 30 xcrun simctl launch "$udid" "$IOS_BUNDLE_ID")"
  launch_pid="$(printf '%s\n' "$launch_out" | awk '{print $NF}')"
  sleep 3
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-01-launch.png" >/dev/null

  # Logical point coordinates derived from actual simulator screen size (fallback 402x874 pt)
  local ios_dims ios_w=402 ios_h=874
  ios_dims="$(run_with_timeout 10 "$axe_bin" displays --udid "$udid" 2>/dev/null | python3 -c '
import re, sys
t = sys.stdin.read()
m = re.search(r"([0-9]{3,4})\s*[x×]\s*([0-9]{3,4})", t)
if m:
    print(f"{m.group(1)} {m.group(2)}")
' || true)"
  if [ -n "$ios_dims" ]; then
    ios_w="$(printf '%s\n' "$ios_dims" | awk '{print $1}')"
    ios_h="$(printf '%s\n' "$ios_dims" | awk '{print $2}')"
  fi
  echo "[ios] logical display size: ${ios_w}x${ios_h} pt"
  # Family shell layout-derived logical point coordinates (family_search / family_tray / family_spaces).
  # Invar renders on Metal without per-control AX elements; search_y adapts dynamically to iOS keyboard top.
  local search_x=$(( ios_w * 40 / 100 ))
  local reading_bar_y=$(( ios_h * 939 / 1000 )) tabs_btn_x=$(( ios_w * 12 / 100 ))
  local fab_x=$(( ios_w * 50 / 100 )) fab_y=$(( ios_h * 939 / 1000 ))
  # (the Spaces' row of pills, its middle 23pt under the screen's safe head: a tap and a swipe alike)
  local spaces_row_y
  spaces_row_y="$(run_py_engine ios-spaces-y "$ios_h")"
  local spaces_swipe_start_x=$(( ios_w * 85 / 100 )) spaces_swipe_end_x=$(( ios_w * 15 / 100 ))
  local incog_card_x=$(( ios_w * 82 / 100 ))

  # Cold-start Settings Sync=Off UI assertion: tap [0] Spaces badge -> Settings gear -> verify Sync=Off -> Back -> + FAB
  echo "[ios] verifying cold-start Settings Sync=Off..."
  local spaces_badge_x=$(( ios_w * 905 / 1000 ))
  local settings_btn_x=$(( ios_w * 905 / 1000 ))
  local nav_top_y=$(( spaces_row_y + 7 ))
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$spaces_badge_x" -y "$nav_top_y" >/dev/null
  sleep 0.9
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$settings_btn_x" -y "$reading_bar_y" >/dev/null
  sleep 1.1
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-01b-settings-sync-off.png" >/dev/null
  local ios_cold_log="$OUT_DIR/ios-coldstart.log"
  if ! run_with_timeout 30 xcrun simctl spawn "$udid" log show --style compact --start "$start_ts" \
    --predicate 'process == "Zan" OR eventMessage CONTAINS "zan_mobile" OR eventMessage CONTAINS "page_error"' \
    > "$ios_cold_log"; then
    echo "FAIL: failed to collect iOS cold-start simulator logs from $udid" >&2
    exit 1
  fi
  run_py_engine verify-sync-off "$OUT_DIR/ios-01b-settings-sync-off.png" "$ios_cold_log"
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x $(( ios_w * 8 / 100 )) -y "$nav_top_y" >/dev/null
  sleep 0.9
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$fab_x" -y "$fab_y" >/dev/null
  sleep 1.3

  # Open Page A
  local pre_page_a_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_page_a_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  echo "[ios] opening Page A: $url_a"
  ios_type_url_with_axe "$axe_bin" "$udid" "$search_x" "$(ios_search_field_y "$axe_bin" "$udid" "$ios_h")" "$url_a"
  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_page_a_lines" "/page-a" \
    --timeout 15 --poll-ms 250 \
    --pid-check ps -p "$launch_pid"
  sleep 1
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-02-page-a.png" >/dev/null

  # Scroll Page A to bottom, wait boundedly for yellow target to cover tap point, then verify tap
  echo "[ios] verifying Page A last-line visibility & tap above floating bottom bar..."
  local swipe_x=$(( ios_w / 2 ))
  local swipe_y1=$(( ios_h * 75 / 100 ))
  local swipe_y2=$(( ios_h * 18 / 100 ))
  local bottom_tap_y=$(( ios_h - 86 ))
  for _ in 1 2 3 4; do
    run_with_timeout 15 "$axe_bin" swipe --udid "$udid" --start-x "$swipe_x" --start-y "$swipe_y1" --end-x "$swipe_x" --end-y "$swipe_y2" --duration 0.18 >/dev/null
    sleep 0.4
  done
  sleep 0.6
  local bottom_att bottom_painted=0
  for bottom_att in $(seq 1 8); do
    run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-02a-page-a-bottom.png" >/dev/null
    if run_py_engine verify-bottom-line-visible "$OUT_DIR/ios-02a-page-a-bottom.png" "$swipe_x" "$bottom_tap_y" "$ios_w" "$ios_h"; then
      bottom_painted=1
      break
    fi
    if [ "$bottom_att" -lt 8 ]; then
      cp -f "$OUT_DIR/ios-02a-page-a-bottom.png" "$OUT_DIR/ios-02a-page-a-bottom.attempt-${bottom_att}.png" || {
        echo "FAIL: failed to preserve attempt artifact $OUT_DIR/ios-02a-page-a-bottom.png -> $OUT_DIR/ios-02a-page-a-bottom.attempt-${bottom_att}.png" >&2
        exit 1
      }
      run_with_timeout 15 "$axe_bin" swipe --udid "$udid" --start-x "$swipe_x" --start-y "$swipe_y1" --end-x "$swipe_x" --end-y "$swipe_y2" --duration 0.18 >/dev/null
      sleep 0.6
    fi
  done
  if [ "$bottom_painted" -ne 1 ]; then
    run_py_engine verify-bottom-line-visible "$OUT_DIR/ios-02a-page-a-bottom.png" "$swipe_x" "$bottom_tap_y" "$ios_w" "$ios_h"
  fi
  local pre_bottom_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_bottom_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  echo "[ios] tapping Page A bottom target at (${swipe_x}, ${bottom_tap_y})"
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$swipe_x" -y "$bottom_tap_y" >/dev/null
  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_bottom_lines" "/page-a-bottom-hit" \
    --timeout 10 --poll-ms 200 \
    --pid-check ps -p "$launch_pid"
  sleep 0.6
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-02b-page-a-bottom-tapped.png" >/dev/null
  run_py_engine verify-bottom-line-tap "$OUT_DIR/ios-02a-page-a-bottom.png" "$OUT_DIR/ios-02b-page-a-bottom-tapped.png" "$OUT_DIR/smoke-server.log" "$pre_bottom_lines"
  # Unfold bottom bar by swiping down slightly so tabs button is exposed
  run_with_timeout 15 "$axe_bin" swipe --udid "$udid" --start-x "$swipe_x" --start-y $(( ios_h * 35 / 100 )) --end-x "$swipe_x" --end-y $(( ios_h * 75 / 100 )) --duration 0.3 >/dev/null
  sleep 0.9

  # Reading bar tab-count -> Spaces -> New Tab FAB -> Page B
  echo "[ios] opening new normal tab for Page B: $url_b"
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$tabs_btn_x" -y "$reading_bar_y" >/dev/null
  sleep 1.2
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-03-tabs.png" >/dev/null
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$fab_x" -y "$fab_y" >/dev/null
  sleep 1.5
  local pre_page_b_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_page_b_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  ios_type_url_with_axe "$axe_bin" "$udid" "$search_x" "$(ios_search_field_y "$axe_bin" "$udid" "$ios_h")" "$url_b"
  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_page_b_lines" "/page-b" \
    --timeout 15 --poll-ms 250 \
    --pid-check ps -p "$launch_pid"
  sleep 1
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-04-page-b.png" >/dev/null

  # Reading bar tab-count -> Spaces -> swipe to Incognito Space -> New Tab FAB -> Incognito page
  local pre_incog_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_incog_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  echo "[ios] opening Private tab: $url_incog"
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$tabs_btn_x" -y "$reading_bar_y" >/dev/null
  sleep 1.2
  run_with_timeout 15 "$axe_bin" swipe --udid "$udid" --start-x "$spaces_swipe_start_x" --start-y "$spaces_row_y" --end-x "$spaces_swipe_end_x" --end-y "$spaces_row_y" --duration 0.3 >/dev/null
  sleep 0.8
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$incog_card_x" -y "$spaces_row_y" >/dev/null
  sleep 1.0
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$fab_x" -y "$fab_y" >/dev/null
  sleep 1.5
  ios_type_url_with_axe "$axe_bin" "$udid" "$search_x" "$(ios_search_field_y "$axe_bin" "$udid" "$ios_h")" "$url_incog"
  # Mechanically prove /incognito actually loaded with HTTP 200 before testing zero-leak!
  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_incog_lines" "/incognito" \
    --timeout 15 --poll-ms 250 \
    --pid-check ps -p "$launch_pid"
  sleep 1
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-05-incognito.png" >/dev/null

  # iOS background privacy snapshot cover assertion (QA1838): background app via Home to trigger
  # sceneWillResignActive / sceneDidEnterBackground and verify SplashBoard snapshot privacy shield.
  echo "[ios] verifying Incognito background privacy snapshot cover..."
  local pre_kill_data_dir before_snaps_file
  pre_kill_data_dir="$(run_with_timeout 15 xcrun simctl get_app_container "$udid" "$IOS_BUNDLE_ID" data)"
  before_snaps_file="$OUT_DIR/ios-splashboard-before.tsv"
  python3 - "$pre_kill_data_dir/Library/SplashBoard/Snapshots/sceneID:${IOS_BUNDLE_ID}-default" "$before_snaps_file" <<'PYSNAP'
import os, sys
sdir, outp = sys.argv[1], sys.argv[2]
with open(outp, "w", encoding="utf-8") as f:
    if os.path.isdir(sdir):
        for fn in sorted(os.listdir(sdir)):
            fp = os.path.join(sdir, fn)
            if os.path.isfile(fp):
                f.write(f"{fn}\t{os.path.getmtime(fp):.6f}\t{os.path.getsize(fp)}\n")
PYSNAP
  local bg_ts
  bg_ts="$(python3 -c 'import time; print(f"{time.time():.3f}")')"
  run_with_timeout 15 "$axe_bin" button home --udid "$udid" >/dev/null
  sleep 2.0
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-05c-home-screen.png" >/dev/null
  run_py_engine verify-ios-privacy-snapshot \
    "$OUT_DIR/ios-05-incognito.png" \
    "$pre_kill_data_dir/Library/SplashBoard/Snapshots" \
    "$OUT_DIR/ios-05b-incognito-background.png" \
    "$bg_ts" \
    --bundle-id "$IOS_BUNDLE_ID" \
    --before-snaps "$before_snaps_file"

  # Cold kill
  echo "[ios] cold-killing $IOS_BUNDLE_ID..."
  run_with_timeout 20 xcrun simctl terminate "$udid" "$IOS_BUNDLE_ID"
  sleep 1.5

  # Read mobile_state.json from data container
  local data_dir found_state state_file="$OUT_DIR/mobile_state.json" log_file="$OUT_DIR/ios-sim.log"
  data_dir="$(run_with_timeout 15 xcrun simctl get_app_container "$udid" "$IOS_BUNDLE_ID" data)"
  found_state="$(find "$data_dir" -name mobile_state.json 2>/dev/null | head -n 1 || true)"
  if [ -z "$found_state" ] || [ ! -s "$found_state" ]; then
    echo "FAIL: mobile_state.json not found in iOS app container ($data_dir)" >&2
    exit 1
  fi
  cp "$found_state" "$state_file"
  echo "[ios] extracted mobile_state.json from $found_state:"
  cat "$state_file"
  echo ""

  # Collect simulator logs for Zan process (fail hard if log collection fails)
  if ! run_with_timeout 30 xcrun simctl spawn "$udid" log show --style compact --start "$start_ts" \
    --predicate 'process == "Zan" OR eventMessage CONTAINS "zan_mobile" OR eventMessage CONTAINS "page_error"' \
    > "$log_file"; then
    echo "FAIL: failed to collect iOS simulator logs from $udid" >&2
    exit 1
  fi

  # Mechanical assertions
  run_py_engine verify ios "$state_file" "$log_file" "" \
    --app-id "$IOS_BUNDLE_ID" \
    "${url_a}::${PAGE_A_TITLE}" \
    "${url_b}::${PAGE_B_TITLE}" \
    --forbid "/incognito" "${INCOG_TITLE}" "zan-incognito"
  run_py_engine verify-sync-off "$OUT_DIR/ios-01b-settings-sync-off.png" "$log_file" --state "$state_file"

  # Cold relaunch and verify live HTTP 200 reload + fresh post-relaunch mobile_state.json + logs
  local pre_relaunch_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_relaunch_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  local relaunch_ts
  relaunch_ts="$(date -u '+%Y-%m-%d %H:%M:%S+0000')"
  IOS_LOG_START_TS="$relaunch_ts"
  echo "[ios] cold-relaunching $IOS_BUNDLE_ID..."
  local launch_start_mono
  launch_start_mono="$(run_py_engine mono-now)"
  local relaunch_out
  relaunch_out="$(run_with_timeout 30 xcrun simctl launch "$udid" "$IOS_BUNDLE_ID")"
  echo "[ios] relaunched: $relaunch_out"

  local relaunch_pid relaunch_log="$OUT_DIR/ios-relaunch.log"
  local relaunch_state="$OUT_DIR/mobile_state.after-relaunch.json"
  relaunch_pid="$(printf '%s\n' "$relaunch_out" | awk '{print $NF}')"
  if ! ps -p "$relaunch_pid" >/dev/null 2>&1; then
    run_with_timeout 30 xcrun simctl spawn "$udid" log show --style compact --start "$relaunch_ts" \
      --predicate 'process == "Zan" OR eventMessage CONTAINS "zan_mobile" OR eventMessage CONTAINS "page_error"' \
      > "$relaunch_log" 2>/dev/null || true
    echo "FAIL: iOS app process $relaunch_pid exited after cold relaunch" >&2
    exit 1
  fi
  if ! run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_relaunch_lines" "/page-b" \
    --start-mono "$launch_start_mono" \
    --timeout 15 --poll-ms 250 \
    --pid-check ps -p "$relaunch_pid" | tee "$OUT_DIR/relaunch.txt"; then
    run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-06-after-relaunch.png" >/dev/null 2>&1 || true
    run_with_timeout 30 xcrun simctl spawn "$udid" log show --style compact --start "$relaunch_ts" \
      --predicate 'process == "Zan" OR eventMessage CONTAINS "zan_mobile" OR eventMessage CONTAINS "page_error"' \
      > "$relaunch_log" 2>/dev/null || true
    exit 1
  fi
  # Poll up to ~10s after HTTP 200 until WKWebView paints Page B green content (reject persistent white/blank screen).
  local paint_try paint_ok=0
  for paint_try in $(seq 1 20); do
    run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-06-after-relaunch.png" >/dev/null
    if run_py_engine verify-relaunch-paint "$OUT_DIR/ios-06-after-relaunch.png"; then
      paint_ok=1
      break
    fi
    if [ "$paint_try" -lt 20 ]; then
      cp -f "$OUT_DIR/ios-06-after-relaunch.png" "$OUT_DIR/ios-06-after-relaunch.attempt-${paint_try}.png" || {
        echo "FAIL: failed to preserve attempt artifact $OUT_DIR/ios-06-after-relaunch.png -> $OUT_DIR/ios-06-after-relaunch.attempt-${paint_try}.png" >&2
        exit 1
      }
      sleep 0.5
    fi
  done
  if [ "$paint_ok" -ne 1 ]; then
    run_py_engine verify-relaunch-paint "$OUT_DIR/ios-06-after-relaunch.png"
  fi
  if ! ps -p "$relaunch_pid" >/dev/null 2>&1; then
    echo "FAIL: iOS app process $relaunch_pid exited after cold relaunch" >&2
    exit 1
  fi
  if ! run_with_timeout 30 xcrun simctl spawn "$udid" log show --style compact --start "$relaunch_ts" \
    --predicate 'process == "Zan" OR eventMessage CONTAINS "zan_mobile" OR eventMessage CONTAINS "page_error"' \
    > "$relaunch_log"; then
    echo "FAIL: failed to collect post-relaunch iOS simulator logs from $udid" >&2
    exit 1
  fi
  found_state="$(find "$data_dir" -name mobile_state.json 2>/dev/null | head -n 1 || true)"
  if [ -z "$found_state" ] || [ ! -s "$found_state" ]; then
    echo "FAIL: post-relaunch mobile_state.json missing in iOS app container ($data_dir)" >&2
    exit 1
  fi
  cp "$found_state" "$relaunch_state"
  run_py_engine verify ios "$relaunch_state" "$relaunch_log" "" \
    --app-id "$IOS_BUNDLE_ID" \
    "${url_a}::${PAGE_A_TITLE}" \
    "${url_b}::${PAGE_B_TITLE}" \
    --forbid "/incognito" "${INCOG_TITLE}" "zan-incognito"
  run_py_engine verify-sync-off "$OUT_DIR/ios-01b-settings-sync-off.png" "$relaunch_log" --state "$relaunch_state"

  # Open To = Spaces cold-start check (Spaces -> Settings -> Open To -> Spaces -> cold-kill -> cold-relaunch)
  echo "[ios] verifying Open To = Spaces cold-start..."
  local dod3_ts
  dod3_ts="$(date -u '+%Y-%m-%d %H:%M:%S+0000')"
  IOS_LOG_START_TS="$dod3_ts"
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$tabs_btn_x" -y "$reading_bar_y" >/dev/null
  sleep 1.0
  local dod3_settings_png="$OUT_DIR/ios-07a-settings.png"
  local dod3_open_to_png="$OUT_DIR/ios-07b-open-to.png"
  local dod3_open_to_xy="" dod3_spaces_xy="" dod3_att dod3_rc=1
  for dod3_att in 1 2 3; do
    run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$settings_btn_x" -y "$reading_bar_y" >/dev/null
    sleep 1.2
    run_with_timeout 20 xcrun simctl io "$udid" screenshot "$dod3_settings_png" >/dev/null
    set +e
    dod3_open_to_xy="$(run_py_engine find-ocr-tap "$dod3_settings_png" "$ios_w" "$ios_h" '^open\s+to\b' --require-row '\bsettings\b')"
    dod3_rc=$?
    set -e
    if [ "$dod3_rc" -eq 0 ] && [ -n "$dod3_open_to_xy" ]; then
      break
    fi
    if [ "$dod3_rc" -eq 20 ] && [ "$dod3_att" -lt 3 ]; then
      cp -f "$dod3_settings_png" "$OUT_DIR/ios-07a-settings.attempt-${dod3_att}.png" || {
        echo "FAIL: failed to preserve attempt artifact $dod3_settings_png" >&2
        exit 1
      }
      sleep 0.8
      continue
    fi
    exit "${dod3_rc:-1}"
  done
  [ -n "$dod3_open_to_xy" ] || { echo "FAIL: Open To row coordinates missing on iOS" >&2; exit 1; }
  local open_to_x open_to_y
  read -r open_to_x open_to_y <<< "$dod3_open_to_xy"
  dod3_rc=1
  for dod3_att in 1 2; do
    run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$open_to_x" -y "$open_to_y" >/dev/null
    sleep 1.0
    run_with_timeout 20 xcrun simctl io "$udid" screenshot "$dod3_open_to_png" >/dev/null
    set +e
    dod3_spaces_xy="$(run_py_engine find-open-to-spaces-tap "$dod3_open_to_png" "$ios_w" "$ios_h")"
    dod3_rc=$?
    set -e
    if [ "$dod3_rc" -eq 0 ] && [ -n "$dod3_spaces_xy" ]; then
      break
    fi
    if [ "$dod3_rc" -eq 20 ] && [ "$dod3_att" -lt 2 ]; then
      cp -f "$dod3_open_to_png" "$OUT_DIR/ios-07b-open-to.attempt-${dod3_att}.png" || {
        echo "FAIL: failed to preserve attempt artifact $dod3_open_to_png" >&2
        exit 1
      }
      sleep 0.8
      continue
    fi
    exit "${dod3_rc:-1}"
  done
  [ -n "$dod3_spaces_xy" ] || { echo "FAIL: Spaces option coordinates missing on iOS" >&2; exit 1; }
  local spaces_opt_x spaces_opt_y
  read -r spaces_opt_x spaces_opt_y <<< "$dod3_spaces_xy"
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$spaces_opt_x" -y "$spaces_opt_y" >/dev/null
  sleep 1.0
  local dod3_state="$OUT_DIR/mobile_state.open-to-spaces.json"
  local dod3_state_ok=0
  for dod3_att in $(seq 1 10); do
    found_state="$(find "$data_dir" -name mobile_state.json 2>/dev/null | head -n 1 || true)"
    if [ -n "$found_state" ] && [ -s "$found_state" ]; then
      cp "$found_state" "$dod3_state"
      if run_py_engine check-open-to "$dod3_state" spaces; then
        dod3_state_ok=1
        break
      fi
    fi
    sleep 0.5
  done
  if [ "$dod3_state_ok" -ne 1 ]; then
    echo "FAIL: mobile_state.json did not persist open_to=spaces on iOS" >&2
    exit 1
  fi
  local dod3_old_pid="$relaunch_pid"
  if [ -z "$dod3_old_pid" ] || ! ps -p "$dod3_old_pid" >/dev/null 2>&1; then
    echo "FAIL: iOS app process $dod3_old_pid is not running before Open To = Spaces cold-kill" >&2
    exit 1
  fi
  local pre_dod3_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_dod3_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  run_with_timeout 20 xcrun simctl terminate "$udid" "$IOS_BUNDLE_ID"
  local dod3_dead=0
  for dod3_att in $(seq 1 20); do
    if ! ps -p "$dod3_old_pid" >/dev/null 2>&1; then
      dod3_dead=1
      break
    fi
    sleep 0.25
  done
  if [ "$dod3_dead" -ne 1 ]; then
    echo "FAIL: iOS app process $dod3_old_pid still alive after simctl terminate" >&2
    exit 1
  fi
  local dod3_launch_mono dod3_launch_out dod3_pid dod3_log="$OUT_DIR/ios-open-to-spaces.log"
  dod3_launch_mono="$(run_py_engine mono-now)"
  dod3_launch_out="$(run_with_timeout 30 xcrun simctl launch "$udid" "$IOS_BUNDLE_ID")"
  dod3_pid="$(printf '%s\n' "$dod3_launch_out" | awk '{print $NF}')"
  if [ -z "$dod3_pid" ] || [ "$dod3_pid" = "$dod3_old_pid" ] || ! ps -p "$dod3_pid" >/dev/null 2>&1; then
    run_with_timeout 30 xcrun simctl spawn "$udid" log show --style compact --start "$dod3_ts" \
      --predicate 'process == "Zan" OR eventMessage CONTAINS "zan_mobile" OR eventMessage CONTAINS "page_error"' \
      > "$dod3_log" 2>/dev/null || true
    echo "FAIL: iOS Open To = Spaces relaunch did not start a new live process (old_pid=$dod3_old_pid, new_pid=$dod3_pid)" >&2
    exit 1
  fi
  local dod3_paint_try dod3_screen_ok=0 dod3_screen_rc=1
  for dod3_paint_try in $(seq 1 20); do
    run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-07-open-to-spaces.png" >/dev/null
    set +e
    run_py_engine verify-open-to-spaces-screen "$OUT_DIR/ios-07-open-to-spaces.png" "$PAGE_A_TITLE" "$PAGE_B_TITLE"
    dod3_screen_rc=$?
    set -e
    if [ "$dod3_screen_rc" -eq 0 ]; then
      dod3_screen_ok=1
      break
    fi
    cp -f "$OUT_DIR/ios-07-open-to-spaces.png" "$OUT_DIR/ios-07-open-to-spaces.attempt-${dod3_paint_try}.png" || {
      echo "FAIL: failed to preserve attempt artifact $OUT_DIR/ios-07-open-to-spaces.png" >&2
      exit 1
    }
    if [ "$dod3_paint_try" -lt 20 ]; then
      sleep 0.5
    fi
  done
  run_py_engine sleep-until-elapsed "$dod3_launch_mono" 5.0
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-07-open-to-spaces.png" >/dev/null
  if ! run_with_timeout 30 xcrun simctl spawn "$udid" log show --style compact --start "$dod3_ts" \
    --predicate 'process == "Zan" OR eventMessage CONTAINS "zan_mobile" OR eventMessage CONTAINS "page_error"' \
    > "$dod3_log"; then
    echo "FAIL: failed to collect iOS simulator logs after Open To = Spaces cold relaunch" >&2
    exit 1
  fi
  if ! ps -p "$dod3_pid" >/dev/null 2>&1; then
    echo "FAIL: iOS app process $dod3_pid exited after Open To = Spaces cold relaunch" >&2
    exit 1
  fi
  if [ "$dod3_screen_ok" -ne 1 ]; then
    run_py_engine verify-open-to-spaces-screen "$OUT_DIR/ios-07-open-to-spaces.png" "$PAGE_A_TITLE" "$PAGE_B_TITLE"
  fi
  run_py_engine verify-open-to-spaces ios "$dod3_state" "$dod3_log" "$OUT_DIR/smoke-server.log" "$pre_dod3_lines" "$OUT_DIR/ios-07-open-to-spaces.png" "" \
    --app-id "$IOS_BUNDLE_ID" \
    "${url_a}::${PAGE_A_TITLE}" \
    "${url_b}::${PAGE_B_TITLE}" \
    --forbid "/incognito" "${INCOG_TITLE}" "zan-incognito"
  run_py_engine verify-required-artifacts ios "$OUT_DIR"
  echo "[ios] PASS: iOS Simulator smoke + cold-kill restore verified (udid=$udid, pid=$dod3_pid, old_pid=$dod3_old_pid)"
}

warn_if_high_local_load() {
  if [ "$TACTILE_MODE" -eq 0 ] && [ -n "${CI:-}" ]; then
    return 0
  fi
  local load1
  load1="$(uptime 2>/dev/null | sed -E 's/.*load averages?:[[:space:]]*([0-9]+(\.[0-9]+)?).*/\1/' || true)"
  if [[ "$load1" =~ ^[0-9]+(\.[0-9]+)?$ ]]; then
    python3 - "$load1" <<'PY' || true
import sys
v = float(sys.argv[1])
if v > 18.0:
    sys.stderr.write(f"[warn] high local 1m load detected ({v:.2f} > 18.0); simulator timing may be slower or risk ANR\n")
PY
  fi
}

run_android_tactile_smoke() {
  [ -f "$APK_PATH" ] || { echo "ERROR: APK not found: $APK_PATH" >&2; exit 2; }
  validate_identifier "--app-id" "$ANDROID_APP_ID"
  if [ -n "$ANDROID_SERIAL" ]; then
    validate_emulator_serial "$ANDROID_SERIAL"
  fi
  command -v adb >/dev/null 2>&1 || { echo "ERROR: adb not found on PATH" >&2; exit 1; }
  mkdir -p "$OUT_DIR"

  local serial="$ANDROID_SERIAL"
  if [ -n "$serial" ]; then
    local explicit_port="${serial#emulator-}"
    if ! acquire_emu_lock "$explicit_port"; then
      echo "ERROR: emulator $serial is currently locked by another sim-smoke.sh run" >&2
      exit 1
    fi
    if ! run_with_timeout 15 adb devices | awk '$2=="device"{print $1}' | grep -qx "$serial"; then
      echo "ERROR: specified --serial $serial is not online" >&2
      exit 1
    fi
    echo "[tactile-android] reusing existing emulator $serial (exclusive lock acquired)"
  else
    command -v emulator >/dev/null 2>&1 || { echo "ERROR: emulator not found on PATH" >&2; exit 1; }
    acquire_free_emu_port
    local port="$PICKED_EMU_PORT"
    serial="emulator-${port}"
    local emu_log="$OUT_DIR/emulator-${ANDROID_AVD}.log"
    local emu_cmd=(emulator -avd "$ANDROID_AVD" -no-window -no-audio -no-boot-anim -no-snapshot -gpu host -port "$port")
    if [ "${#EMULATOR_EXTRA_ARGS[@]}" -gt 0 ]; then
      emu_cmd+=("${EMULATOR_EXTRA_ARGS[@]}")
    fi
    echo "[tactile-android] booting AVD '$ANDROID_AVD' on $serial (${emu_cmd[*]})..."
    "${emu_cmd[@]}" >"$emu_log" 2>&1 &
    STARTED_EMU_PID=$!
    STARTED_EMU_SERIAL="$serial"

    run_with_timeout 120 adb -s "$serial" wait-for-device
    assert_owned_emu_alive
    CONFIRMED_OWNED_EMU=1
    local booted="" i
    for i in $(seq 1 90); do
      assert_owned_emu_alive
      booted="$(run_with_timeout 10 adb -s "$serial" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r' || true)"
      if [ "$booted" = "1" ]; then break; fi
      sleep 2
    done
    if [ "$booted" != "1" ]; then
      echo "ERROR: Android emulator $serial did not finish booting within 180s" >&2
      exit 1
    fi
    sleep 3
  fi

  assert_owned_emu_alive
  local wv_dump="$OUT_DIR/webviewupdate.txt"
  run_with_timeout 20 adb -s "$serial" shell dumpsys webviewupdate > "$wv_dump"
  run_py_engine check-webview "$wv_dump" >/dev/null
  ANDROID_ACTIVE_SERIAL="$serial"
  android_enforce_ascii_ime "$serial"

  # Reuse sim-smoke.sh self-signed TLS cert + WebView SPKI allowlist + adb reverse (never cleartext HTTP)
  TMP_WORK="$(mktemp -d "${TMPDIR:-/tmp}/zan-sim-smoke.XXXXXX")"
  local tls_cert="$TMP_WORK/smoke.crt"
  local tls_key="$TMP_WORK/smoke.key"
  run_with_timeout 20 openssl req -x509 -newkey rsa:2048 -nodes \
    -keyout "$tls_key" -out "$tls_cert" -days 1 \
    -subj "/CN=127.0.0.1" -addext "subjectAltName=IP:127.0.0.1,DNS:localhost" >/dev/null 2>&1
  local spki_hash
  spki_hash="$(openssl x509 -in "$tls_cert" -pubkey -noout | openssl pkey -pubin -outform der | openssl dgst -sha256 -binary | openssl base64 | tr -d '\r\n')"

  local has_prev_wv
  has_prev_wv="$(run_with_timeout 10 adb -s "$serial" shell '[ -f /data/local/tmp/webview-command-line ] && echo YES || echo NO' | tr -d '\r')"
  if [ "$has_prev_wv" = "YES" ]; then
    PREV_WEBVIEW_CMDLINE_B64="$(run_with_timeout 10 adb -s "$serial" shell 'cat /data/local/tmp/webview-command-line' | base64 | tr -d '\r\n')"
    HAD_PREV_WEBVIEW_CMDLINE=1
  fi
  WROTE_WEBVIEW_CMDLINE=1
  run_with_timeout 15 adb -s "$serial" shell "printf '_ --ignore-certificate-errors-spki-list=%s\n' '$spki_hash' > /data/local/tmp/webview-command-line && chmod 644 /data/local/tmp/webview-command-line"

  start_smoke_server "127.0.0.1" "$tls_cert" "$tls_key"
  run_with_timeout 15 adb -s "$serial" reverse --no-rebind "tcp:${SMOKE_PORT}" "tcp:${SMOKE_PORT}" >/dev/null
  CREATED_REVERSE_PORT="$SMOKE_PORT"
  local demo_url="https://127.0.0.1:${SMOKE_PORT}/tactile-demo"

  local wm_out screen_w screen_h screen_dpi
  wm_out="$(run_with_timeout 15 adb -s "$serial" shell wm size | tr -d '\r')"
  screen_w="$(printf '%s\n' "$wm_out" | awk -F'[ x]+' '/Physical size|Override size/{w=$(NF-1)} END{print w}')"
  screen_h="$(printf '%s\n' "$wm_out" | awk -F'[ x]+' '/Physical size|Override size/{h=$NF} END{print h}')"
  screen_dpi="$(run_with_timeout 15 adb -s "$serial" shell wm density | tr -d '\r' | awk '/Physical density|Override density/{d=$NF} END{print d}')"
  [ -n "$screen_w" ] && [ -n "$screen_h" ] || { echo "ERROR: failed to query Android screen size" >&2; exit 1; }
  [[ "$screen_dpi" =~ ^[1-9][0-9]*$ ]] || screen_dpi=420

  local reading_bar_y=$(( screen_h * 943 / 1000 ))
  local tabs_btn_x=$(( screen_w * 12 / 100 ))
  local settings_btn_x=$(( screen_w * 905 / 1000 ))
  local spaces_badge_x=$(( screen_w * 905 / 1000 ))
  local plus_btn_x=$(( screen_w / 2 ))
  local more_btn_x=$(( screen_w * 775 / 1000 ))

  run_with_timeout 15 adb -s "$serial" logcat -c
  run_with_timeout 30 adb -s "$serial" uninstall "$ANDROID_APP_ID" >/dev/null 2>&1 || true
  run_with_timeout 60 adb -s "$serial" install -r "$APK_PATH" >/dev/null
  run_with_timeout 20 adb -s "$serial" shell am start -W -n "${ANDROID_APP_ID}/dev.invar.MainActivity" >/dev/null
  sleep 3.5

  local old_pid
  old_pid="$(android_query_app_pid "$serial" "$ANDROID_APP_ID")"
  [[ "$old_pid" =~ ^[1-9][0-9]*$ ]] || { echo "FAIL: app PID missing after launch on Android" >&2; exit 1; }
  echo "[tactile-android] launched $ANDROID_APP_ID pid=$old_pid"

  local spaces_row_y
  spaces_row_y="$(android_spaces_row_y "$serial" "$screen_w" "$screen_h" "$screen_dpi")"
  local nav_top_y=$(( spaces_row_y + 10 * screen_dpi / 160 ))

  # Step 1: Settings -> Style -> Tactile; verify Settings remains Regular style & state persisted
  run_with_timeout 15 adb -s "$serial" shell input tap "$spaces_badge_x" "$nav_top_y"
  sleep 1.2
  run_with_timeout 15 adb -s "$serial" shell input tap "$settings_btn_x" "$reading_bar_y"
  sleep 1.5
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-00-settings-initial.png"

  local style_xy settings_hdr_xy style_x style_y back_y back_x=$(( screen_w * 10 / 100 ))
  style_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/android-00-settings-initial.png" "$screen_w" "$screen_h" '^style\b' --require-row '\bsettings\b')"
  settings_hdr_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/android-00-settings-initial.png" "$screen_w" "$screen_h" "$TACTILE_SETTINGS_HEADER_RE")"
  read -r style_x style_y <<< "$style_xy"
  read -r _ back_y <<< "$settings_hdr_xy"

  run_with_timeout 15 adb -s "$serial" shell input tap "$style_x" "$style_y"
  sleep 1.2
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-00b-style-page.png"
  local tac_xy tac_x tac_y
  tac_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/android-00b-style-page.png" "$screen_w" "$screen_h" "$TACTILE_STYLE_OPTION_RE")"
  read -r tac_x tac_y <<< "$tac_xy"
  run_with_timeout 15 adb -s "$serial" shell input tap "$tac_x" "$tac_y"
  sleep 1.2

  run_with_timeout 15 adb -s "$serial" shell input tap "$back_x" "$back_y"
  sleep 1.2
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-01-settings-tactile-selected.png"
  run_py_engine ocr-assert "$OUT_DIR/android-01-settings-tactile-selected.png" --must '\bsettings\b' --must '\btactile\b'
  android_pull_state_json "$serial" "$ANDROID_APP_ID" "$OUT_DIR/android-mobile_state-before-kill.json"
  run_py_engine check-ui-style "$OUT_DIR/android-mobile_state-before-kill.json" tactile "before cold kill"

  # Step 2: Tactile Spaces -> Edit Space -> horizontal swipe Icons -> Emoji
  run_with_timeout 15 adb -s "$serial" shell input tap "$back_x" "$back_y"
  sleep 1.5
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-02-tactile-spaces.png"
  local work_xy work_x work_y
  work_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/android-02-tactile-spaces.png" "$screen_w" "$screen_h" 'work.*design')"
  read -r _ work_y <<< "$work_xy"
  work_x=$(( screen_w * 15 / 100 ))

  run_with_timeout 15 adb -s "$serial" shell input tap "$work_x" "$work_y"
  sleep 1.5
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-02b-edit-space-icons.png"
  run_py_engine ocr-assert "$OUT_DIR/android-02b-edit-space-icons.png" --must 'edit\s+space' --must '\bicons\b' --must '\bemoji\b'
  local edit_hdr_xy icons_tab_xy edit_hdr_y icons_tab_y
  edit_hdr_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/android-02b-edit-space-icons.png" "$screen_w" "$screen_h" 'edit\s+space')"
  icons_tab_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/android-02b-edit-space-icons.png" "$screen_w" "$screen_h" '\bicons\b')"
  read -r _ edit_hdr_y <<< "$edit_hdr_xy"
  read -r _ icons_tab_y <<< "$icons_tab_xy"

  local swipe_y=$(( icons_tab_y + screen_h * 15 / 100 ))
  if [ "$swipe_y" -gt $(( screen_h - 180 )) ]; then swipe_y=$(( screen_h - 180 )); fi
  local swipe_x1=$(( screen_w * 82 / 100 )) swipe_x2=$(( screen_w * 18 / 100 ))
  run_with_timeout 15 adb -s "$serial" shell input swipe "$swipe_x1" "$swipe_y" "$swipe_x2" "$swipe_y" 300
  sleep 1.2
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-02c-edit-space-emoji.png"
  run_py_engine diff-region "$OUT_DIR/android-02b-edit-space-icons.png" "$OUT_DIR/android-02c-edit-space-emoji.png" 0.60 0.92 0.02
  run_py_engine ocr-assert "$OUT_DIR/android-02c-edit-space-emoji.png" --must 'edit\s+space' --must '\bemoji\b'
  local edit_hdr_after_xy emoji_tab_xy edit_hdr_after_y emoji_tab_y
  edit_hdr_after_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/android-02c-edit-space-emoji.png" "$screen_w" "$screen_h" 'edit\s+space')"
  emoji_tab_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/android-02c-edit-space-emoji.png" "$screen_w" "$screen_h" '\bemoji\b')"
  read -r _ edit_hdr_after_y <<< "$edit_hdr_after_xy"
  read -r _ emoji_tab_y <<< "$emoji_tab_xy"
  local emoji_pick_x=$(( screen_w * 10 / 100 ))
  local emoji_pick_y=$(( emoji_tab_y + screen_h * 65 / 1000 ))
  run_with_timeout 15 adb -s "$serial" shell input tap "$emoji_pick_x" "$emoji_pick_y"
  sleep 1.0
  run_with_timeout 15 adb -s "$serial" shell input tap $(( screen_w * 11 / 100 )) "$edit_hdr_after_y"
  sleep 1.2
  android_pull_state_json "$serial" "$ANDROID_APP_ID" "$OUT_DIR/android-mobile_state-after-emoji.json"
  run_py_engine check-space-emoji "$OUT_DIR/android-mobile_state-before-kill.json" "$OUT_DIR/android-mobile_state-after-emoji.json" space-work
  echo "[tactile-android] PASS step 2: Edit Space horizontal swipe Icons->Emoji + persisted emoji icon verified"

  # Step 3: Real local HTTPS page (HTTP 200) -> Page menu Sheet (Find in Page + Move to Another Space)
  local pre_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  run_with_timeout 15 adb -s "$serial" shell input tap "$plus_btn_x" "$reading_bar_y"
  sleep 1.5
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-02d-search.png"
  local srch_xy srch_x srch_y
  if srch_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/android-02d-search.png" "$screen_w" "$screen_h" 'search' 2>/dev/null)"; then
    read -r srch_x srch_y <<< "$srch_xy"
    run_with_timeout 15 adb -s "$serial" shell input tap "$srch_x" "$srch_y"
    sleep 0.6
  fi
  run_with_timeout 15 adb -s "$serial" shell input text "$demo_url"
  sleep 0.5
  run_with_timeout 15 adb -s "$serial" shell input keyevent 66

  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_lines" "/tactile-demo" --timeout 15 --poll-ms 250
  sleep 1.5
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-02e-tactile-page.png"
  run_py_engine ocr-assert "$OUT_DIR/android-02e-tactile-page.png" \
    --must 'zan\s+tactile\s+page' \
    --forbid 'webpage\s+not\s+available' \
    --forbid 'ERR_CLEARTEXT_NOT_PERMITTED'

  run_with_timeout 15 adb -s "$serial" shell input tap "$more_btn_x" "$reading_bar_y"
  sleep 1.5
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-03-tactile-page-sheet.png"
  run_py_engine ocr-assert "$OUT_DIR/android-03-tactile-page-sheet.png" \
    --must 'find\s+in\s+page' \
    --must 'move\s+to\s+another\s+space' \
    --forbid 'webpage\s+not\s+available' \
    --forbid 'ERR_CLEARTEXT_NOT_PERMITTED'
  echo "[tactile-android] PASS step 3: Tactile Page Sheet verified (Find in Page + Move to Another Space visible)"

  # Step 4: Force-kill & cold-relaunch -> verify PID changed, Tactile persisted, Spaces restored, 0 crashes
  local pre_kill_pid
  pre_kill_pid="$(android_query_app_pid "$serial" "$ANDROID_APP_ID")"
  [ "$pre_kill_pid" = "$old_pid" ] || { echo "FAIL: pre-kill PID mismatch on Android (expected=$old_pid got=$pre_kill_pid)" >&2; exit 1; }
  run_with_timeout 15 adb -s "$serial" shell am force-stop "$ANDROID_APP_ID"
  local gone_pid="" kill_i
  for kill_i in 1 2 3 4 5 6 7 8 9 10; do
    gone_pid="$(android_query_app_pid "$serial" "$ANDROID_APP_ID")"
    if [ "$gone_pid" = "__NO_PID__" ]; then break; fi
    sleep 0.5
  done
  [ "$gone_pid" = "__NO_PID__" ] || { echo "FAIL: app still running after force-stop: $gone_pid" >&2; exit 1; }

  local relaunch_pre_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    relaunch_pre_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  run_with_timeout 20 adb -s "$serial" shell am start -W -n "${ANDROID_APP_ID}/dev.invar.MainActivity" >/dev/null
  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$relaunch_pre_lines" "/tactile-demo" --timeout 20 --poll-ms 250
  local new_pid
  new_pid="$(android_query_app_pid "$serial" "$ANDROID_APP_ID")"
  [[ "$new_pid" =~ ^[1-9][0-9]*$ ]] && [ "$new_pid" != "$old_pid" ] || {
    echo "FAIL: cold-relaunch PID check failed (old_pid=$old_pid new_pid=$new_pid)" >&2; exit 1
  }
  local paint_ok=0 paint_i ocr_rc=1
  for paint_i in 1 2 3 4 5 6 7 8 9 10; do
    sleep 1.0
    run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-04-after-cold-relaunch-tactile.png"
    set +e
    run_py_engine ocr-assert "$OUT_DIR/android-04-after-cold-relaunch-tactile.png" \
      --must 'zan\s+tactile\s+page' \
      --forbid 'webpage\s+not\s+available' \
      --forbid 'ERR_CLEARTEXT_NOT_PERMITTED'
    ocr_rc=$?
    set -e
    if [ "$ocr_rc" -eq 0 ]; then
      paint_ok=1
      break
    elif [ "$ocr_rc" -ne 1 ]; then
      echo "FAIL: cold-relaunch Tactile page aborted with non-retryable ocr-assert rc=$ocr_rc" >&2
      exit "$ocr_rc"
    fi
  done
  [ "$paint_ok" -eq 1 ] || { echo "FAIL: cold-relaunch Tactile page did not paint within 10s" >&2; exit 1; }

  run_with_timeout 15 adb -s "$serial" shell input tap "$tabs_btn_x" "$reading_bar_y"
  sleep 1.5
  run_with_timeout 20 adb -s "$serial" exec-out screencap -p > "$OUT_DIR/android-05-after-cold-relaunch-tactile-spaces.png"
  run_py_engine ocr-assert "$OUT_DIR/android-05-after-cold-relaunch-tactile-spaces.png" --must 'work\b' --must '\bdesign\b' --must 'zan\s+tactile\s+demo'

  android_pull_state_json "$serial" "$ANDROID_APP_ID" "$OUT_DIR/android-mobile_state-after-relaunch.json"
  run_py_engine check-ui-style "$OUT_DIR/android-mobile_state-after-relaunch.json" tactile "after cold relaunch"
  local end_pid
  end_pid="$(android_query_app_pid "$serial" "$ANDROID_APP_ID")"
  [ "$end_pid" = "$new_pid" ] || { echo "FAIL: app PID not alive at end of Android tactile smoke (expected=$new_pid got=$end_pid)" >&2; exit 1; }

  if ! capture_android_logcat "$serial" "$OUT_DIR/android-logcat.txt" 25; then
    echo "[tactile-android] FAIL: failed to collect Android logcat from $serial" >&2
    exit 1
  fi
  run_py_engine check-tactile-log android "$OUT_DIR/android-logcat.txt" --app-id "$ANDROID_APP_ID"
  echo "[tactile-android] ALL_PASS=true old_pid=$old_pid new_pid=$new_pid"
}

query_ios_logical_display_size() {
  local axe_bin="$1" udid="$2" ios_dims="" q_w="" q_h=""
  if ! ios_dims="$(run_with_timeout 10 "$axe_bin" displays --udid "$udid" 2>/dev/null | python3 -c '
import re, sys
t = sys.stdin.read()
m = re.search(r"([0-9]{3,4})\s*[x×]\s*([0-9]{3,4})", t)
if m:
    print(f"{m.group(1)} {m.group(2)}")
')"; then
    echo "FAIL: axe displays command failed or timed out for udid=$udid" >&2
    return 1
  fi
  if [ -n "$ios_dims" ]; then
    q_w="$(printf '%s\n' "$ios_dims" | awk '{print $1}')"
    q_h="$(printf '%s\n' "$ios_dims" | awk '{print $2}')"
    if [[ "$q_w" =~ ^[1-9][0-9]*$ ]] && [[ "$q_h" =~ ^[1-9][0-9]*$ ]] && [ "$q_w" -ge 320 ] && [ "$q_w" -le 1500 ] && [ "$q_h" -ge 480 ] && [ "$q_h" -le 2000 ]; then
      printf '%s %s\n' "$q_w" "$q_h"
      return 0
    fi
  fi
  echo "FAIL: failed to query valid iOS logical display size via axe displays (got: ${ios_dims:-empty})" >&2
  return 1
}

run_ios_tactile_smoke() {
  [ -d "$APP_PATH" ] || { echo "ERROR: iOS .app bundle not found: $APP_PATH" >&2; exit 2; }
  validate_identifier "--bundle-id" "$IOS_BUNDLE_ID"
  command -v xcrun >/dev/null 2>&1 || { echo "ERROR: xcrun not found on PATH" >&2; exit 1; }
  local axe_bin
  axe_bin="$(resolve_axe_bin)"
  [ -n "$axe_bin" ] || { echo "ERROR: 'axe' CLI not found on PATH" >&2; exit 1; }
  mkdir -p "$OUT_DIR"

  local udid
  if [ -n "$IOS_UDID" ]; then
    udid="$IOS_UDID"
    local state
    state="$(run_with_timeout 15 xcrun simctl list devices | grep "$udid" | head -n 1 || true)"
    [ -n "$state" ] || { echo "ERROR: specified --udid $udid not found" >&2; exit 1; }
    if [[ "$state" != *"(Booted)"* ]]; then
      run_with_timeout 90 xcrun simctl boot "$udid"
      run_with_timeout 90 xcrun simctl bootstatus "$udid" -b >/dev/null
      sleep 2
    fi
  else
    create_ephemeral_ios_sim
    udid="$CREATED_IOS_UDID"
    echo "[tactile-ios] booting ephemeral isolated simulator $udid..."
    run_with_timeout 90 xcrun simctl boot "$udid"
    run_with_timeout 90 xcrun simctl bootstatus "$udid" -b >/dev/null
    sleep 2
  fi

  IOS_ACTIVE_UDID="$udid"
  start_smoke_server "127.0.0.1"
  local demo_url="http://127.0.0.1:${SMOKE_PORT}/tactile-demo"

  run_with_timeout 30 xcrun simctl terminate "$udid" "$IOS_BUNDLE_ID" >/dev/null 2>&1 || true
  run_with_timeout 30 xcrun simctl uninstall "$udid" "$IOS_BUNDLE_ID" >/dev/null 2>&1 || true
  run_with_timeout 60 xcrun simctl install "$udid" "$APP_PATH"

  local start_ts
  start_ts="$(date -u '+%Y-%m-%d %H:%M:%S+0000')"
  IOS_LOG_START_TS="$start_ts"

  local launch_out old_pid
  launch_out="$(run_with_timeout 30 xcrun simctl launch "$udid" "$IOS_BUNDLE_ID")"
  old_pid="$(printf '%s\n' "$launch_out" | awk '{print $NF}')"
  [[ "$old_pid" =~ ^[1-9][0-9]*$ ]] || { echo "FAIL: app PID missing after launch on iOS" >&2; exit 1; }
  echo "[tactile-ios] launched $IOS_BUNDLE_ID pid=$old_pid"
  sleep 3.0

  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-00-launch.png" >/dev/null
  local ios_dims ios_w="" ios_h=""
  if ! ios_dims="$(query_ios_logical_display_size "$axe_bin" "$udid")"; then
    exit 1
  fi
  read -r ios_w ios_h <<< "$ios_dims"
  echo "[tactile-ios] logical display size: ${ios_w}x${ios_h} pt"
  local reading_bar_y=$(( ios_h * 939 / 1000 ))
  local tabs_btn_x=$(( ios_w * 12 / 100 ))
  local settings_btn_x=$(( ios_w * 905 / 1000 ))
  local spaces_badge_x=$(( ios_w * 905 / 1000 ))
  local plus_btn_x=$(( ios_w / 2 ))
  local more_btn_x=$(( ios_w * 775 / 1000 ))
  local spaces_row_y nav_top_y
  spaces_row_y="$(run_py_engine ios-spaces-y "$ios_h")"
  nav_top_y=$(( spaces_row_y + 7 ))

  # Dismiss first-time keyboard tip if present
  local cont_xy cx cy
  if cont_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/ios-00-launch.png" "$ios_w" "$ios_h" '^continue$' 2>/dev/null)"; then
    read -r cx cy <<< "$cont_xy"
    run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$cx" -y "$cy" >/dev/null
    sleep 0.8
  fi

  # Step 1: Settings -> Style -> Tactile; verify Settings remains Regular style & state persisted
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$spaces_badge_x" -y "$nav_top_y" >/dev/null
  sleep 1.2
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$settings_btn_x" -y "$reading_bar_y" >/dev/null
  sleep 1.5
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-00-settings-initial.png" >/dev/null

  local style_xy settings_hdr_xy style_x style_y back_y back_x=$(( ios_w * 10 / 100 ))
  style_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/ios-00-settings-initial.png" "$ios_w" "$ios_h" '^style\b' --require-row '\bsettings\b')"
  settings_hdr_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/ios-00-settings-initial.png" "$ios_w" "$ios_h" "$TACTILE_SETTINGS_HEADER_RE")"
  read -r style_x style_y <<< "$style_xy"
  read -r _ back_y <<< "$settings_hdr_xy"

  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$style_x" -y "$style_y" >/dev/null
  sleep 1.2
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-00b-style-page.png" >/dev/null
  local tac_xy tac_x tac_y
  tac_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/ios-00b-style-page.png" "$ios_w" "$ios_h" "$TACTILE_STYLE_OPTION_RE")"
  read -r tac_x tac_y <<< "$tac_xy"
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$tac_x" -y "$tac_y" >/dev/null
  sleep 1.2

  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$back_x" -y "$back_y" >/dev/null
  sleep 1.2
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-01-settings-tactile-selected.png" >/dev/null
  run_py_engine ocr-assert "$OUT_DIR/ios-01-settings-tactile-selected.png" --must '\bsettings\b' --must '\btactile\b'

  local data_dir state_file
  data_dir="$(run_with_timeout 15 xcrun simctl get_app_container "$udid" "$IOS_BUNDLE_ID" data)"
  state_file="$(find "$data_dir" -name mobile_state.json 2>/dev/null | head -n 1 || true)"
  [ -n "$state_file" ] && [ -s "$state_file" ] || { echo "FAIL: mobile_state.json missing on iOS" >&2; exit 1; }
  cp "$state_file" "$OUT_DIR/ios-mobile_state-before-kill.json"
  run_py_engine check-ui-style "$OUT_DIR/ios-mobile_state-before-kill.json" tactile "before cold kill"

  # Step 2: Tactile Spaces -> Edit Space -> horizontal swipe Icons -> Emoji
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$back_x" -y "$back_y" >/dev/null
  sleep 1.5
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-02-tactile-spaces.png" >/dev/null
  local work_xy work_x work_y
  work_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/ios-02-tactile-spaces.png" "$ios_w" "$ios_h" 'work.*design')"
  read -r _ work_y <<< "$work_xy"
  work_x=$(( ios_w * 15 / 100 ))

  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$work_x" -y "$work_y" >/dev/null
  sleep 1.5
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-02b-edit-space-icons.png" >/dev/null
  run_py_engine ocr-assert "$OUT_DIR/ios-02b-edit-space-icons.png" --must 'edit\s+space' --must '\bicons\b' --must '\bemoji\b'
  local edit_hdr_xy icons_tab_xy edit_hdr_y icons_tab_y
  edit_hdr_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/ios-02b-edit-space-icons.png" "$ios_w" "$ios_h" 'edit\s+space')"
  icons_tab_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/ios-02b-edit-space-icons.png" "$ios_w" "$ios_h" '\bicons\b')"
  read -r _ edit_hdr_y <<< "$edit_hdr_xy"
  read -r _ icons_tab_y <<< "$icons_tab_xy"

  local swipe_y=$(( icons_tab_y + ios_h * 15 / 100 ))
  if [ "$swipe_y" -gt $(( ios_h - 80 )) ]; then swipe_y=$(( ios_h - 80 )); fi
  local swipe_x1=$(( ios_w * 82 / 100 )) swipe_x2=$(( ios_w * 18 / 100 ))
  run_with_timeout 15 "$axe_bin" swipe --udid "$udid" --start-x "$swipe_x1" --start-y "$swipe_y" --end-x "$swipe_x2" --end-y "$swipe_y" --duration 0.3 >/dev/null
  sleep 1.2
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-02c-edit-space-emoji.png" >/dev/null
  run_py_engine diff-region "$OUT_DIR/ios-02b-edit-space-icons.png" "$OUT_DIR/ios-02c-edit-space-emoji.png" 0.60 0.92 0.02
  run_py_engine ocr-assert "$OUT_DIR/ios-02c-edit-space-emoji.png" --must 'edit\s+space' --must '\bemoji\b'
  local edit_hdr_after_xy emoji_tab_xy edit_hdr_after_y emoji_tab_y
  edit_hdr_after_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/ios-02c-edit-space-emoji.png" "$ios_w" "$ios_h" 'edit\s+space')"
  emoji_tab_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/ios-02c-edit-space-emoji.png" "$ios_w" "$ios_h" '\bemoji\b')"
  read -r _ edit_hdr_after_y <<< "$edit_hdr_after_xy"
  read -r _ emoji_tab_y <<< "$emoji_tab_xy"
  local emoji_pick_x=$(( ios_w * 10 / 100 ))
  local emoji_pick_y=$(( emoji_tab_y + ios_h * 65 / 1000 ))
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$emoji_pick_x" -y "$emoji_pick_y" >/dev/null
  sleep 1.0
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x $(( ios_w * 11 / 100 )) -y "$edit_hdr_after_y" >/dev/null
  sleep 1.2
  cp "$state_file" "$OUT_DIR/ios-mobile_state-after-emoji.json"
  run_py_engine check-space-emoji "$OUT_DIR/ios-mobile_state-before-kill.json" "$OUT_DIR/ios-mobile_state-after-emoji.json" space-work
  echo "[tactile-ios] PASS step 2: Edit Space horizontal swipe Icons->Emoji + persisted emoji icon verified"

  # Step 3: Real local HTTP page (HTTP 200) -> Page menu Sheet (Find in Page + Move to Another Space)
  local pre_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    pre_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$plus_btn_x" -y "$reading_bar_y" >/dev/null
  sleep 1.5
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-02d-search.png" >/dev/null
  local srch_xy srch_x srch_y
  if srch_xy="$(run_py_engine find-ocr-tap "$OUT_DIR/ios-02d-search.png" "$ios_w" "$ios_h" 'search' 2>/dev/null)"; then
    read -r srch_x srch_y <<< "$srch_xy"
    run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$srch_x" -y "$srch_y" >/dev/null
    sleep 0.6
  fi
  run_with_timeout 15 "$axe_bin" type "$demo_url" --udid "$udid" >/dev/null
  sleep 0.5
  run_with_timeout 15 "$axe_bin" key 40 --udid "$udid" >/dev/null

  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$pre_lines" "/tactile-demo" --timeout 15 --poll-ms 250
  sleep 1.5
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-02e-tactile-page.png" >/dev/null
  run_py_engine ocr-assert "$OUT_DIR/ios-02e-tactile-page.png" \
    --must 'zan\s+tactile\s+page' \
    --forbid 'webpage\s+not\s+available' \
    --forbid 'ERR_CLEARTEXT_NOT_PERMITTED'

  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$more_btn_x" -y "$reading_bar_y" >/dev/null
  sleep 1.5
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-03-tactile-page-sheet.png" >/dev/null
  run_py_engine ocr-assert "$OUT_DIR/ios-03-tactile-page-sheet.png" \
    --must 'find\s+in\s+page' \
    --must 'move\s+to\s+another\s+space' \
    --forbid 'webpage\s+not\s+available' \
    --forbid 'ERR_CLEARTEXT_NOT_PERMITTED'
  echo "[tactile-ios] PASS step 3: Tactile Page Sheet verified (Find in Page + Move to Another Space visible)"

  # Step 4: Force-kill & cold-relaunch -> verify PID changed, Tactile persisted, Spaces restored, 0 crashes
  ps -p "$old_pid" >/dev/null 2>&1 || { echo "FAIL: iOS app $old_pid not alive before cold kill" >&2; exit 1; }
  run_with_timeout 20 xcrun simctl terminate "$udid" "$IOS_BUNDLE_ID"
  local kill_i
  for kill_i in 1 2 3 4 5 6 7 8 9 10; do
    if ! ps -p "$old_pid" >/dev/null 2>&1; then break; fi
    sleep 0.5
  done
  if ps -p "$old_pid" >/dev/null 2>&1; then
    echo "FAIL: iOS app $old_pid still running after simctl terminate" >&2
    exit 1
  fi
  local relaunch_pre_lines=0
  if [ -f "$OUT_DIR/smoke-server.log" ]; then
    relaunch_pre_lines="$(wc -l < "$OUT_DIR/smoke-server.log" | tr -d '[:space:]')"
  fi
  local relaunch_out new_pid
  relaunch_out="$(run_with_timeout 30 xcrun simctl launch "$udid" "$IOS_BUNDLE_ID")"
  new_pid="$(printf '%s\n' "$relaunch_out" | awk '{print $NF}')"
  [[ "$new_pid" =~ ^[1-9][0-9]*$ ]] && [ "$new_pid" != "$old_pid" ] && ps -p "$new_pid" >/dev/null 2>&1 || {
    echo "FAIL: cold-relaunch PID check failed (old_pid=$old_pid new_pid=$new_pid)" >&2; exit 1
  }
  run_py_engine wait-request "$OUT_DIR/smoke-server.log" "$relaunch_pre_lines" "/tactile-demo" --timeout 20 --poll-ms 250
  local paint_ok=0 paint_i ocr_rc=1
  for paint_i in 1 2 3 4 5 6 7 8 9 10; do
    sleep 1.0
    run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-04-after-cold-relaunch-tactile.png" >/dev/null
    set +e
    run_py_engine ocr-assert "$OUT_DIR/ios-04-after-cold-relaunch-tactile.png" \
      --must 'zan\s+tactile\s+page' \
      --forbid 'webpage\s+not\s+available' \
      --forbid 'ERR_CLEARTEXT_NOT_PERMITTED'
    ocr_rc=$?
    set -e
    if [ "$ocr_rc" -eq 0 ]; then
      paint_ok=1
      break
    elif [ "$ocr_rc" -ne 1 ]; then
      echo "FAIL: cold-relaunch Tactile page aborted with non-retryable ocr-assert rc=$ocr_rc" >&2
      exit "$ocr_rc"
    fi
  done
  [ "$paint_ok" -eq 1 ] || { echo "FAIL: cold-relaunch Tactile page did not paint within 10s" >&2; exit 1; }

  run_with_timeout 15 "$axe_bin" tap --udid "$udid" -x "$tabs_btn_x" -y "$reading_bar_y" >/dev/null
  sleep 1.5
  run_with_timeout 20 xcrun simctl io "$udid" screenshot "$OUT_DIR/ios-05-after-cold-relaunch-tactile-spaces.png" >/dev/null
  run_py_engine ocr-assert "$OUT_DIR/ios-05-after-cold-relaunch-tactile-spaces.png" --must 'work\b' --must '\bdesign\b' --must 'zan\s+tactile\s+demo'

  cp "$state_file" "$OUT_DIR/ios-mobile_state-after-relaunch.json"
  run_py_engine check-ui-style "$OUT_DIR/ios-mobile_state-after-relaunch.json" tactile "after cold relaunch"
  ps -p "$new_pid" >/dev/null 2>&1 || { echo "FAIL: iOS app $new_pid exited before end of tactile smoke" >&2; exit 1; }

  if ! run_with_timeout 30 xcrun simctl spawn "$udid" log show --style compact --start "$start_ts" \
    --predicate 'process == "Zan" OR eventMessage CONTAINS "zan_mobile" OR eventMessage CONTAINS "page_error"' \
    > "$OUT_DIR/ios-console.log"; then
    echo "[tactile-ios] FAIL: failed to collect iOS simulator logs from $udid" >&2
    exit 1
  fi
  run_py_engine check-tactile-log ios "$OUT_DIR/ios-console.log"
  echo "[tactile-ios] ALL_PASS=true old_pid=$old_pid new_pid=$new_pid"
}

# --- Argument Parsing ---

while [ "$#" -gt 0 ]; do
  case "$1" in
    --self-test) MODE="self-test" ;;
    --ios-sim) MODE="ios-sim" ;;
    --android-apk) MODE="android-apk" ;;
    --tactile) TACTILE_MODE=1 ;;
    --ab-summary)
      MODE="ab-summary"
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --ab-summary requires a JSON file path or '-'" >&2; exit 2; }
      AB_INPUT_PATH="$1"
      ;;
    --ab-threshold-ms)
      shift; [ "$#" -gt 0 ] && [ -n "$1" ] || { echo "ERROR: --ab-threshold-ms requires a non-empty number" >&2; exit 2; }
      AB_THRESHOLD_MS="$1"
      ;;
    --ab-format)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --ab-format requires both, json, or table" >&2; exit 2; }
      AB_FORMAT="$1"
      ;;
    --ab-json-out)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --ab-json-out requires a path" >&2; exit 2; }
      AB_JSON_OUT="$1"
      ;;
    --coldstart-ab-spec)
      MODE="coldstart-ab-spec"
      if [ "$#" -ge 2 ] && [[ "$2" =~ ^[1-9][0-9]*$ ]]; then
        shift
        AB_SPEC_PAIRS="$1"
      fi
      ;;
    --app)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --app requires a path" >&2; exit 2; }
      APP_PATH="$1"
      ;;
    --udid)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --udid requires a value" >&2; exit 2; }
      IOS_UDID="$1"
      ;;
    --bundle-id)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --bundle-id requires a value" >&2; exit 2; }
      IOS_BUNDLE_ID="$1"
      ;;
    --apk)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --apk requires a path" >&2; exit 2; }
      APK_PATH="$1"
      ;;
    --avd)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --avd requires a name" >&2; exit 2; }
      ANDROID_AVD="$1"
      ;;
    --serial)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --serial requires a value" >&2; exit 2; }
      ANDROID_SERIAL="$1"
      ;;
    --app-id)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --app-id requires a value" >&2; exit 2; }
      ANDROID_APP_ID="$1"
      ;;
    --emulator-arg)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --emulator-arg requires a value" >&2; exit 2; }
      EMULATOR_EXTRA_ARGS+=("$1")
      ;;
    --emulator-args)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --emulator-args requires a string" >&2; exit 2; }
      set -f
      # shellcheck disable=SC2206
      _parsed_emu_args=($1)
      set +f
      if [ "${#_parsed_emu_args[@]}" -gt 0 ]; then
        EMULATOR_EXTRA_ARGS+=("${_parsed_emu_args[@]}")
      fi
      unset _parsed_emu_args
      ;;
    --rounds)
      shift
      [[ "${1:-}" =~ ^[1-9][0-9]*$ ]] && [ "$1" -gt 0 ] 2>/dev/null || {
        echo "ERROR: --rounds requires a positive integer" >&2; exit 2
      }
      ROUNDS="$1"
      ;;
    --out-dir)
      shift; [ "$#" -gt 0 ] || { echo "ERROR: --out-dir requires a path" >&2; exit 2; }
      OUT_DIR="$1"
      ;;
    -h|--help) usage; exit 0 ;;
    *) echo "ERROR: unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

run_shell_self_tests() {
  local td
  td="$(mktemp -d "${TMPDIR:-/tmp}/zan-sim-smoke-sh-test.XXXXXX")"
  local no_to_bin="$td/no-timeout-bin"
  mkdir -p "$no_to_bin"
  ln -s "$(command -v python3)" "$no_to_bin/python3"
  ln -s "$(command -v cat)" "$no_to_bin/cat"

  # 1. Verify run_with_timeout Python fallback preserves stdin byte-for-byte when timeout/gtimeout are absent
  local in_file="$td/stdin-in.bin"
  local out_file="$td/stdin-out.bin"
  printf 'line-1: _ --flag="quoted"\nline-2: 0123456789 !@#$%%^&*()\n' > "$in_file"
  PATH="$no_to_bin" run_with_timeout 5 cat < "$in_file" > "$out_file"
  if ! cmp -s "$in_file" "$out_file"; then
    rm -rf "$td"
    echo "ERROR: run_with_timeout python fallback corrupted stdin" >&2
    exit 1
  fi
  echo "[self-test] PASS shell (run_with_timeout-stdin-passthrough): Python fallback preserved stdin byte-for-byte"

  # 2. Verify partial write failure on webview-command-line restores exact original bytes in cleanup (even without timeout/gtimeout)
  local mock_file="$td/mock-webview-cmdline"
  local orig_file="$td/orig-webview-cmdline"
  printf '_ --orig-webview-flag=42\n' > "$orig_file"
  cp "$orig_file" "$mock_file"
  local prev_b64
  prev_b64="$(base64 < "$mock_file" | tr -d '\r\n')"
  cat > "$no_to_bin/adb" <<'MOCKADB'
#!/bin/bash
set -euo pipefail
if [ "${1:-}" = "-s" ]; then shift 2; fi
if [ "${1:-}" = "shell" ]; then shift; fi
cmd="${1:-}"
case "$cmd" in
  *"cat > /data/local/tmp/webview-command-line"*)
    cat > "$MOCK_WV_FILE"
    ;;
  *"printf '_ --ignore-certificate-errors-spki-list="*)
    printf '_ --corrupted-partial-write\n' > "$MOCK_WV_FILE"
    exit 1
    ;;
  *)
    exit 0
    ;;
esac
MOCKADB
  chmod +x "$no_to_bin/adb"

  local sub_rc=0
  (
    PATH="$no_to_bin"
    export MOCK_WV_FILE="$mock_file"
    ANDROID_ACTIVE_SERIAL="emulator-5598"
    STARTED_EMU_PID=""
    PREV_WEBVIEW_CMDLINE_B64="$prev_b64"
    HAD_PREV_WEBVIEW_CMDLINE=1
    WROTE_WEBVIEW_CMDLINE=1
    trap cleanup EXIT
    run_with_timeout 5 adb -s "$ANDROID_ACTIVE_SERIAL" shell "printf '_ --ignore-certificate-errors-spki-list=abc\n' > /data/local/tmp/webview-command-line && chmod 644 /data/local/tmp/webview-command-line"
  ) || sub_rc=$?

  if [ "$sub_rc" -eq 0 ]; then
    rm -rf "$td"
    echo "ERROR: partial-write simulation unexpectedly succeeded" >&2
    exit 1
  fi
  if ! cmp -s "$orig_file" "$mock_file"; then
    rm -rf "$td"
    echo "ERROR: cleanup failed to restore original webview-command-line bytes" >&2
    exit 1
  fi
  rm -rf "$td"
  echo "[self-test] PASS shell (webview-cmdline-partial-write-restore): cleanup restored exact original bytes after partial write failure"

  # 3. Verify cleanup captures failure diagnostics on rc != 0 without overwriting existing screenshots or clearing OUT_DIR
  local diag_td
  diag_td="$(mktemp -d "${TMPDIR:-/tmp}/zan-sim-smoke-diag-test.XXXXXX")"
  local diag_bin="$diag_td/bin"
  local diag_out="$diag_td/out"
  mkdir -p "$diag_bin" "$diag_out"
  ln -s "$(command -v python3)" "$diag_bin/python3"
  ln -s "$(command -v head)" "$diag_bin/head"
  ln -s "$(command -v tr)" "$diag_bin/tr"
  ln -s "$(command -v grep)" "$diag_bin/grep"
  ln -s "$(command -v rm)" "$diag_bin/rm"
  ln -s "$(command -v cp)" "$diag_bin/cp"
  printf 'EXISTING_PNG_BYTES' > "$diag_out/android-02-page-a.png"
  cat > "$diag_bin/adb" <<MOCKADB_DIAG
#!/bin/bash
set -euo pipefail
if [ "\${1:-}" = "-s" ]; then shift 2; fi
case "\${1:-}" in
  exec-out)
    printf 'FAKE_PNG_FAILURE_FRAME'
    ;;
  pull)
    cp "$diag_td/guest_logcat.tmp" "\$3"
    ;;
  shell)
    shift
    case "\$*" in
      *"logcat -d >"*)
        printf 'E/ZanMobile: simulated failure logcat\\n' > "$diag_td/guest_logcat.tmp"
        ;;
      *"rm -f '/data/local/tmp/zan-logcat-"*)
        rm -f "$diag_td/guest_logcat.tmp"
        ;;
      *"find . -name mobile_state.json"*)
        printf './files/mobile_state.json\\n'
        ;;
      *"cat ./files/mobile_state.json"*)
        printf '{"tabs":[]}\\n'
        ;;
    esac
    ;;
esac
MOCKADB_DIAG
  chmod +x "$diag_bin/adb"

  local diag_rc=0
  (
    PATH="$diag_bin"
    OUT_DIR="$diag_out"
    ANDROID_ACTIVE_SERIAL="emulator-5596"
    ANDROID_APP_ID="surf.afk.zan"
    STARTED_EMU_PID=""
    trap cleanup EXIT
    exit 1
  ) 2>/dev/null || diag_rc=$?

  if [ "$diag_rc" -eq 0 ] || \
     [ ! -s "$diag_out/android-failure-logcat.log" ] || \
     [ ! -s "$diag_out/android-failure-screen.png" ] || \
     [ ! -s "$diag_out/mobile_state.failure.json" ] || \
     [ "$(cat "$diag_out/android-02-page-a.png")" != "EXISTING_PNG_BYTES" ]; then
    rm -rf "$diag_td"
    echo "ERROR: cleanup failure-diagnostic capture did not preserve existing files or capture diagnostics" >&2
    exit 1
  fi
  rm -rf "$diag_td"
  echo "[self-test] PASS shell (failure-diagnostics-preserve-outdir): cleanup captured logcat/screen/state without clobbering existing screenshots"

  # 4. Verify ios_search_field_y parses piped axe describe-ui JSON for open keyboard and falls back when closed
  local ios_y_td
  ios_y_td="$(mktemp -d "${TMPDIR:-/tmp}/zan-sim-smoke-ios-y-test.XXXXXX")"
  local mock_axe="$ios_y_td/mock-axe"
  cat > "$mock_axe" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' "${MOCK_AXE_JSON:-}"
EOF
  chmod +x "$mock_axe"
  local y_510 y_600 y_closed
  y_510="$(MOCK_AXE_JSON='{"AXLabel":"root","children":[{"AXLabel":"q","frame":{"x":0,"y":510,"width":40,"height":42},"children":[]}]}' ios_search_field_y "$mock_axe" "TEST-UDID" 874)"
  y_600="$(MOCK_AXE_JSON='{"AXLabel":"root","children":[{"AXLabel":"q","frame":{"x":0,"y":600,"width":40,"height":42},"children":[]}]}' ios_search_field_y "$mock_axe" "TEST-UDID" 874)"
  y_closed="$(MOCK_AXE_JSON='{"AXLabel":"root","children":[{"AXLabel":"Work","frame":{"x":0,"y":120,"width":200,"height":40},"children":[]}]}' ios_search_field_y "$mock_axe" "TEST-UDID" 874)"
  local y_667 y_852 y_667_kb
  y_667="$(MOCK_AXE_JSON='{}' ios_search_field_y "$mock_axe" "TEST-UDID" 667)"
  y_852="$(MOCK_AXE_JSON='{}' ios_search_field_y "$mock_axe" "TEST-UDID" 852)"
  y_667_kb="$(MOCK_AXE_JSON='{"AXLabel":"root","children":[{"AXLabel":"q","frame":{"x":0,"y":407,"width":40,"height":42},"children":[]}]}' ios_search_field_y "$mock_axe" "TEST-UDID" 667)"
  rm -rf "$ios_y_td"
  if [ "$y_510" != "248" ] || [ "$y_600" != "338" ] || [ "$y_closed" != "612" ] || [ "$y_667" != "405" ] || [ "$y_852" != "590" ] || [ "$y_667_kb" != "145" ]; then
    echo "ERROR: ios_search_field_y mismatch: y_510=$y_510 (want 248), y_600=$y_600 (want 338), y_closed=$y_closed (want 612), 375x667 closed=$y_667 (want 405) keyboard=$y_667_kb (want 145), 393x852 closed=$y_852 (want 590)" >&2
    exit 1
  fi
  echo "[self-test] PASS shell (ios-search-field-y-keyboard-coords): dynamic keyboard y (510->248, 600->338), closed (874->612, 667->405, 852->590) and 375x667 keyboard (407->145) verified"

  # 5. Verify disable_ios_sim_keyboard_autocorrect writes/updates valid plists and refuses to overwrite corrupt plists
  local plist_td
  plist_td="$(mktemp -d "${TMPDIR:-/tmp}/zan-sim-smoke-plist-test.XXXXXX")"
  local new_plist="$plist_td/sub/com.apple.Preferences.plist"
  disable_ios_sim_keyboard_autocorrect "$new_plist"
  local existing_plist="$plist_td/existing.plist"
  python3 - "$existing_plist" <<'PY'
import plistlib, sys
with open(sys.argv[1], "wb") as f:
    plistlib.dump({"ExistingKey": "keep-me", "KeyboardAutocorrection": True}, f, fmt=plistlib.FMT_BINARY)
PY
  disable_ios_sim_keyboard_autocorrect "$existing_plist"
  python3 - "$new_plist" "$existing_plist" <<'PY'
import plistlib, sys
keys = (
    "KeyboardAutocorrection",
    "KeyboardPrediction",
    "KeyboardCheckSpelling",
    "KeyboardAutoCapitalization",
    "KeyboardSmartQuotes",
    "KeyboardSmartDashes",
    "KeyboardPeriodShortcut",
)
for p in sys.argv[1:]:
    with open(p, "rb") as f:
        d = plistlib.load(f)
    for k in keys:
        assert d.get(k) is False, f"{p}: expected {k}=False, got {d.get(k)!r}"
with open(sys.argv[2], "rb") as f:
    d2 = plistlib.load(f)
assert d2.get("ExistingKey") == "keep-me", f"lost ExistingKey: {d2!r}"
PY
  local corrupt_plist="$plist_td/corrupt.plist"
  local corrupt_orig="$plist_td/corrupt.orig"
  printf 'NOT_A_VALID_PLIST_CONTENT' > "$corrupt_plist"
  cp "$corrupt_plist" "$corrupt_orig"
  local corrupt_rc=0
  disable_ios_sim_keyboard_autocorrect "$corrupt_plist" 2>/dev/null || corrupt_rc=$?
  if [ "$corrupt_rc" -eq 0 ]; then
    rm -rf "$plist_td"
    echo "ERROR: disable_ios_sim_keyboard_autocorrect accepted corrupt plist" >&2
    exit 1
  fi
  if ! cmp -s "$corrupt_orig" "$corrupt_plist"; then
    rm -rf "$plist_td"
    echo "ERROR: disable_ios_sim_keyboard_autocorrect overwrote corrupt plist" >&2
    exit 1
  fi
  rm -rf "$plist_td"
  echo "[self-test] PASS shell (ios-sim-keyboard-plist-fail-closed): valid create/update preserved keys and corrupt plist rejected without overwrite"

  # 6. Verify android_search_field_y end-to-end with mock adb (visible IME vs hidden fallback + diagnostic log)
  local and_y_td
  and_y_td="$(mktemp -d "${TMPDIR:-/tmp}/zan-sim-smoke-android-y-test.XXXXXX")"
  local and_y_bin="$and_y_td/bin"
  mkdir -p "$and_y_bin"
  ln -s "$(command -v python3)" "$and_y_bin/python3"
  ln -s "$(command -v awk)" "$and_y_bin/awk"
  ln -s "$(command -v grep)" "$and_y_bin/grep"
  ln -s "$(command -v mktemp)" "$and_y_bin/mktemp"
  ln -s "$(command -v rm)" "$and_y_bin/rm"
  ln -s "$(command -v seq)" "$and_y_bin/seq"
  ln -s "$(command -v cat)" "$and_y_bin/cat"
  cat > "$and_y_bin/adb" <<'MOCKADB_IME'
#!/bin/bash
if [[ "$*" == *"dumpsys input_method"* ]]; then
  printf '%s\n' "${MOCK_DUMPSYS_IM:-}"
  exit "${MOCK_IM_RC:-0}"
fi
if [[ "$*" == *"dumpsys display"* ]]; then
  if [ -n "${MOCK_COUNTER_FILE:-}" ]; then
    cnt="$(cat "$MOCK_COUNTER_FILE" 2>/dev/null || echo 0)"
    if [ "$cnt" -ge "${MOCK_LATE_AT:-999}" ]; then
      printf '%s\n' "${MOCK_LATE_DISP:-}"
    else
      printf '%s\n' "${MOCK_DUMPSYS_DISP:-}"
    fi
    exit "${MOCK_DISP_RC:-${MOCK_ADB_RC:-0}}"
  fi
  printf '%s\n' "${MOCK_DUMPSYS_DISP:-}"
  exit "${MOCK_DISP_RC:-${MOCK_ADB_RC:-0}}"
fi
if [ -n "${MOCK_COUNTER_FILE:-}" ]; then
  cnt="$(cat "$MOCK_COUNTER_FILE" 2>/dev/null || echo 0)"
  cnt=$(( cnt + 1 ))
  printf '%s' "$cnt" > "$MOCK_COUNTER_FILE"
  if [ "$cnt" -ge "${MOCK_LATE_AT:-999}" ]; then
    printf '%s\n' "${MOCK_LATE_WIN:-}"
  else
    printf '%s\n' "${MOCK_DUMPSYS_WIN:-}"
  fi
  exit "${MOCK_ADB_RC:-0}"
fi
printf '%s\n' "${MOCK_DUMPSYS_WIN:-}"
exit "${MOCK_ADB_RC:-0}"
MOCKADB_IME
  chmod +x "$and_y_bin/adb"

  local ay_vis ay_vis_log ay_hid ay_hid_log ay_err ay_err_log ay_err_rc=0
  local ay_im_err ay_im_err_log ay_im_err_rc=0
  ay_vis_log="$and_y_td/vis.err"
  ay_hid_log="$and_y_td/hid.err"
  ay_err_log="$and_y_td/err.err"
  ay_im_err_log="$and_y_td/im-err.err"

  # 6a. Legitimate notchless screen (visible statusBars + confirmed primary INTERNAL display with cutout null)
  local as_bar as_notchless as_notchless_log="$and_y_td/notchless.err"
  local notchless_disp='  DisplayDeviceInfo{"Built-in Screen": cutout null, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}'
  as_bar="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 MOCK_DUMPSYS_WIN='InsetsSource id=1 type=statusBars frame=[0,0][360,52] visible=true' MOCK_DUMPSYS_DISP="$notchless_disp" android_spaces_row_y "emulator-5554" 360 800 160 2>/dev/null)"
  as_notchless="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 MOCK_DUMPSYS_WIN='InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true' MOCK_DUMPSYS_DISP="$notchless_disp" android_spaces_row_y "emulator-5554" 1080 2400 420 2>"$as_notchless_log")"
  if [ "$as_bar" != "75" ] || [ "$as_notchless" != "123" ] || ! grep -q "source=window" "$as_notchless_log"; then
    rm -rf "$and_y_td"
    echo "ERROR: android_spaces_row_y notchless test failed: bar=$as_bar (want 75) notchless=$as_notchless (want 123)" >&2
    exit 1
  fi
  echo "[self-test] PASS shell (android-spaces-row-y-notchless): visible statusBars with confirmed notchless primary accepted (52->75, 63@420dpi->123, source=window)"

  # 6b. rc=0 empty initial dumps (and statusBars=63 with empty/EXTERNAL-only display) -> late primary cutout appears -> bounded retry succeeds with 188
  local as_late as_late_log="$and_y_td/late.err" as_late_cnt="$and_y_td/late.cnt"
  local as_late_bar as_late_bar_log="$and_y_td/late-bar.err" as_late_bar_cnt="$and_y_td/late-bar.cnt"
  local ext_line='  DisplayDeviceInfo{"HDMI": uniqueId="local:999", 1920 x 1080, cutout DisplayCutout{insets=Rect(0, 150 - 0, 0)}, type EXTERNAL}'
  local int_line='  DisplayDeviceInfo{"Built-in Screen": uniqueId="local:4619827259835644672", 1080 x 2400, cutout DisplayCutout{insets=Rect(0, 128 - 0, 0)}, type INTERNAL, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}'
  as_late="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 MOCK_COUNTER_FILE="$as_late_cnt" MOCK_LATE_AT=3 MOCK_DUMPSYS_WIN='' MOCK_DUMPSYS_DISP='' MOCK_LATE_DISP="$int_line" android_spaces_row_y "emulator-5554" 1080 2400 420 2>"$as_late_log")"
  as_late_bar="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 MOCK_COUNTER_FILE="$as_late_bar_cnt" MOCK_LATE_AT=3 MOCK_DUMPSYS_WIN='InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true' MOCK_LATE_WIN='InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true' MOCK_DUMPSYS_DISP="$ext_line" MOCK_LATE_DISP="$int_line" android_spaces_row_y "emulator-5554" 1080 2400 420 2>"$as_late_bar_log")"
  if [ "$as_late" != "188" ] || ! grep -q "source=display" "$as_late_log" || ! grep -q "DisplayCutout{insets=Rect(0, 128 - 0, 0)}" "$as_late_log" || \
     [ "$as_late_bar" != "188" ] || ! grep -q "source=display" "$as_late_bar_log"; then
    rm -rf "$and_y_td"
    echo "ERROR: android_spaces_row_y late-cutout retry test failed: y=$as_late bar_y=$as_late_bar (want 188)" >&2
    cat "$as_late_log" "$as_late_bar_log" >&2 || true
    exit 1
  fi
  echo "[self-test] PASS shell (android-spaces-row-y-late-cutout-retry): empty & unconfirmed statusBars=63 retried until primary cutout 128 -> 188 (source=display)"

  # 6c. Permanently missing insets/cutout (empty rc=0, adb rc=1, Android 16 UID conflict, malformed cutout) -> fails [env-not-ready]; late matching UID succeeds with 188
  local as_none="" as_none_rc=0 as_none_log="$and_y_td/none.err"
  as_none="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 ANDROID_INSETS_MAX_ATTEMPTS=3 MOCK_DUMPSYS_WIN='' MOCK_DUMPSYS_DISP='' android_spaces_row_y "emulator-5554" 1080 2400 420 2>"$as_none_log")" || as_none_rc=$?
  local as_err="" as_err_rc=0 as_err_log="$and_y_td/adb-err.err"
  as_err="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 ANDROID_INSETS_MAX_ATTEMPTS=2 MOCK_ADB_RC=1 MOCK_DUMPSYS_WIN='InsetsSource id=1 type=statusBars frame=[0,0][360,52] visible=true' android_spaces_row_y "emulator-5554" 360 800 160 2>"$as_err_log")" || as_err_rc=$?
  local as_uid="" as_uid_rc=0 as_uid_log="$and_y_td/uid-conflict.err"
  local uid1_win=$'  Display: mDisplayId=0 (organized) uniqueId "local:1"\n    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n'
  local uid9_disp='  DisplayDeviceInfo{"Other": uniqueId="local:9", 1080 x 2400, density 420, cutout DisplayCutout{insets=Rect(0, 210 - 0, 0)}, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}'
  local uid1_disp='  DisplayDeviceInfo{"Built-in": uniqueId="local:1", 1080 x 2400, density 420, cutout DisplayCutout{insets=Rect(0, 128 - 0, 0)}, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}'
  as_uid="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 ANDROID_INSETS_MAX_ATTEMPTS=2 MOCK_DUMPSYS_WIN="$uid1_win" MOCK_DUMPSYS_DISP="$uid9_disp" android_spaces_row_y "emulator-5554" 1080 2400 420 2>"$as_uid_log")" || as_uid_rc=$?
  local as_uid_late="" as_uid_late_cnt="$and_y_td/uid-late.cnt"
  as_uid_late="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 MOCK_COUNTER_FILE="$as_uid_late_cnt" MOCK_LATE_AT=3 MOCK_DUMPSYS_WIN="$uid1_win" MOCK_LATE_WIN="$uid1_win" MOCK_DUMPSYS_DISP="$uid9_disp" MOCK_LATE_DISP="$uid1_disp" android_spaces_row_y "emulator-5554" 1080 2400 420 2>/dev/null)"
  local as_badcut="" as_badcut_rc=0 as_badcut_log="$and_y_td/badcut.err"
  local badcut_disp='  DisplayDeviceInfo{"Built-in": uniqueId="local:1", 1080 x 2400, cutout DisplayCutout{insets=Rect(0, xx - 0, 0)}, type INTERNAL, state ON, FLAG_ALLOWED_TO_BE_DEFAULT_DISPLAY}'
  as_badcut="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 ANDROID_INSETS_MAX_ATTEMPTS=2 MOCK_DUMPSYS_WIN="$uid1_win" MOCK_DUMPSYS_DISP="$badcut_disp" android_spaces_row_y "emulator-5554" 1080 2400 420 2>"$as_badcut_log")" || as_badcut_rc=$?
  # R5 P1 shell retry checks: window cutout=210 + dual UID / cross-dump UID conflict must retry -> 188 on recovery, fail [env-not-ready] if persistent, and clean cutout=128 succeeds immediately
  local dual_cut_win=$'  Display: mDisplayId=0 (organized) uniqueId "local:9"\n    mBaseDisplayInfo=DisplayInfo{"Built-in", displayId 0, uniqueId "local:1"}\n    mDisplayCutout=DisplayCutout{insets=Rect(0, 210 - 0, 0)}\n    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n'
  local cross_cut_win=$'  Display: mDisplayId=0 (organized) uniqueId "local:9"\n    mDisplayCutout=DisplayCutout{insets=Rect(0, 210 - 0, 0)}\n    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n'
  local cross_d1_disp=$'  Display 1:\n    mBaseDisplayInfo=DisplayInfo{"Cover", displayId 1, type INTERNAL, uniqueId "local:9"}\n'"$uid9_disp"
  local clean_cut_win=$'  Display: mDisplayId=0 (organized) uniqueId "local:1"\n    mDisplayCutout=DisplayCutout{insets=Rect(0, 128 - 0, 0)}\n    InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true\n'
  local as_dual_retry="" as_dual_cnt="$and_y_td/dual-cut.cnt" as_dual_fail="" as_dual_fail_rc=0 as_dual_fail_log="$and_y_td/dual-cut-fail.err"
  local as_cross_retry="" as_cross_cnt="$and_y_td/cross-cut.cnt" as_cross_fail="" as_cross_fail_rc=0 as_cross_fail_log="$and_y_td/cross-cut-fail.err"
  local as_clean_cut=""
  as_dual_retry="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 MOCK_COUNTER_FILE="$as_dual_cnt" MOCK_LATE_AT=3 MOCK_DUMPSYS_WIN="$dual_cut_win" MOCK_LATE_WIN="$clean_cut_win" MOCK_DUMPSYS_DISP="$uid9_disp" MOCK_LATE_DISP="$uid1_disp" android_spaces_row_y "emulator-5554" 1080 2400 420 2>/dev/null)"
  as_dual_fail="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 ANDROID_INSETS_MAX_ATTEMPTS=2 MOCK_DUMPSYS_WIN="$dual_cut_win" MOCK_DUMPSYS_DISP="$uid9_disp" android_spaces_row_y "emulator-5554" 1080 2400 420 2>"$as_dual_fail_log")" || as_dual_fail_rc=$?
  as_cross_retry="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 MOCK_COUNTER_FILE="$as_cross_cnt" MOCK_LATE_AT=3 MOCK_DUMPSYS_WIN="$cross_cut_win" MOCK_LATE_WIN="$clean_cut_win" MOCK_DUMPSYS_DISP="$cross_d1_disp" MOCK_LATE_DISP="$uid1_disp" android_spaces_row_y "emulator-5554" 1080 2400 420 2>/dev/null)"
  as_cross_fail="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 ANDROID_INSETS_MAX_ATTEMPTS=2 MOCK_DUMPSYS_WIN="$cross_cut_win" MOCK_DUMPSYS_DISP="$cross_d1_disp" android_spaces_row_y "emulator-5554" 1080 2400 420 2>"$as_cross_fail_log")" || as_cross_fail_rc=$?
  as_clean_cut="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 ANDROID_INSETS_MAX_ATTEMPTS=1 MOCK_DUMPSYS_WIN="$clean_cut_win" MOCK_DUMPSYS_DISP="" android_spaces_row_y "emulator-5554" 1080 2400 420 2>/dev/null)"
  if [ "$as_none_rc" -eq 0 ] || [ -n "$as_none" ] || ! grep -q "FAIL \[env-not-ready\]" "$as_none_log" || ! grep -q "source=none" "$as_none_log" || \
     [ "$as_err_rc" -eq 0 ] || [ -n "$as_err" ] || ! grep -q "FAIL \[env-not-ready\]" "$as_err_log" || \
     [ "$as_uid_rc" -eq 0 ] || [ -n "$as_uid" ] || ! grep -q "FAIL \[env-not-ready\]" "$as_uid_log" || \
     [ "$as_uid_late" != "188" ] || \
     [ "$as_badcut_rc" -eq 0 ] || [ -n "$as_badcut" ] || ! grep -q "FAIL \[env-not-ready\]" "$as_badcut_log" || \
     [ "$as_dual_retry" != "188" ] || [ "$as_dual_fail_rc" -eq 0 ] || [ -n "$as_dual_fail" ] || ! grep -q "FAIL \[env-not-ready\]" "$as_dual_fail_log" || \
     [ "$as_cross_retry" != "188" ] || [ "$as_cross_fail_rc" -eq 0 ] || [ -n "$as_cross_fail" ] || ! grep -q "FAIL \[env-not-ready\]" "$as_cross_fail_log" || \
     [ "$as_clean_cut" != "188" ]; then
    rm -rf "$and_y_td"
    echo "ERROR: android_spaces_row_y permanent-missing/UID-conflict/bad-cutout test failed: none_rc=$as_none_rc err_rc=$as_err_rc uid_rc=$as_uid_rc uid_late='$as_uid_late' badcut_rc=$as_badcut_rc dual_retry='$as_dual_retry' dual_fail_rc=$as_dual_fail_rc cross_retry='$as_cross_retry' cross_fail_rc=$as_cross_fail_rc clean_cut='$as_clean_cut'" >&2
    exit 1
  fi
  echo "[self-test] PASS shell (android-spaces-row-y-env-not-ready): missing, adb-fail, Android-16 UID mismatch & malformed cutout failed [env-not-ready]; late UID match -> 188"

  # 6d. Secondary EXTERNAL cutout interference -> ignored alone (fails [env-not-ready]), primary INTERNAL wins when both present
  local as_ext="" as_ext_rc=0 as_ext_log="$and_y_td/ext.err" as_ext_int="" as_ext_int_log="$and_y_td/ext-int.err"
  as_ext="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 ANDROID_INSETS_MAX_ATTEMPTS=2 MOCK_DUMPSYS_WIN='' MOCK_DUMPSYS_DISP="$ext_line" android_spaces_row_y "emulator-5554" 1080 2400 420 2>"$as_ext_log")" || as_ext_rc=$?
  as_ext_int="$(PATH="$and_y_bin" ANDROID_INSETS_RETRY_SLEEP=0 MOCK_DUMPSYS_WIN='InsetsSource id=1 type=statusBars frame=[0,0][1080,63] visible=true' MOCK_DUMPSYS_DISP="$ext_line"$'\n'"$int_line" android_spaces_row_y "emulator-5554" 1080 2400 420 2>"$as_ext_int_log")"
  if [ "$as_ext_rc" -eq 0 ] || [ -n "$as_ext" ] || ! grep -q "ignored_external=1" "$as_ext_log" || \
     [ "$as_ext_int" != "188" ] || ! grep -q "source=display" "$as_ext_int_log"; then
    rm -rf "$and_y_td"
    echo "ERROR: android_spaces_row_y EXTERNAL cutout test failed: ext_rc=$as_ext_rc ext='$as_ext' ext_int='$as_ext_int'" >&2
    exit 1
  fi
  echo "[self-test] PASS shell (android-spaces-row-y-external-cutout): EXTERNAL cutout ignored alone ([env-not-ready]), primary INTERNAL 128 -> 188 won"

  # 6e. CLI verify-incognito-switch enforces Display #0 FLAG_SECURE false->true transition, strict v1 state, and PNG integrity
  local sw_work="$and_y_td/sw-work.png" sw_incog="$and_y_td/sw-incog.png" sw_black="$and_y_td/sw-black.png"
  local sw_state="$and_y_td/sw-work.json" sw_empty_state="$and_y_td/sw-empty.json" sw_bfocus="$and_y_td/sw-bfocus.txt" sw_afocus="$and_y_td/sw-afocus.txt"
  printf '{"version":1,"spaces":[{"id":"space-work","title":"Work"}],"active_space_id":"space-work","tab_snapshot":{"tabs":[]}}\n' > "$sw_state"
  printf '{}\n' > "$sw_empty_state"
  cat > "$sw_bfocus" <<'BFOCUS'
WINDOW MANAGER DISPLAY CONTENTS
  Display: mDisplayId=0 (organized)
    mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}
WINDOW MANAGER WINDOWS
  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:
    mDisplayId=0 mAttrs={(0,0)(fillxfill) fl=LAYOUT_IN_SCREEN SPLIT_TOUCH}
BFOCUS
  cat > "$sw_afocus" <<'AFOCUS'
WINDOW MANAGER DISPLAY CONTENTS
  Display: mDisplayId=0 (organized)
    mCurrentFocus=Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}
WINDOW MANAGER WINDOWS
  Window #4 Window{abc1234 u0 surf.afk.zan/dev.invar.MainActivity}:
    mDisplayId=0 mAttrs={(0,0)(fillxfill) fl=LAYOUT_IN_SCREEN SECURE SPLIT_TOUCH}
AFOCUS
  python3 - "$sw_work" "$sw_incog" "$sw_black" <<'PYPNG'
import struct, sys, zlib
def mk(path, bg, rects):
    rows = []
    for y in range(128):
        r = bytearray(1 + 64 * 3)
        for x in range(64):
            rgb = bg
            for (x0, y0, x1, y1, c) in rects:
                if x0 <= x < x1 and y0 <= y < y1:
                    rgb = c
                    break
            o = 1 + x * 3
            r[o], r[o + 1], r[o + 2] = rgb
        rows.append(bytes(r))
    def ch(t, p): return struct.pack(">I", len(p)) + t + p + struct.pack(">I", zlib.crc32(t + p) & 0xFFFFFFFF)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", 64, 128, 8, 2, 0, 0, 0)) + ch(b"IDAT", zlib.compress(b"".join(rows), 1)) + ch(b"IEND", b""))
mk(sys.argv[1], (246, 247, 252), [(4, 8, 22, 16, (75, 107, 255)), (8, 30, 56, 100, (13, 71, 161))])
mk(sys.argv[2], (18, 19, 24), [(36, 8, 60, 16, (166, 172, 194))])
mk(sys.argv[3], (0, 0, 0), [])
PYPNG
  local sw_stay_rc=0 sw_stay_err="$and_y_td/sw-stay.err" sw_bad_rc=0 sw_bad_err="$and_y_td/sw-bad.err" sw_ok_out="" sw_blk_out=""
  run_py_engine verify-incognito-switch "$sw_work" "$sw_incog" --spaces-row-y 12 --before-state "$sw_state" --after-state "$sw_state" --before-focus "$sw_bfocus" --after-focus "$sw_bfocus" --app-id surf.afk.zan >/dev/null 2>"$sw_stay_err" || sw_stay_rc=$?
  run_py_engine verify-incognito-switch "$sw_work" "$sw_incog" --spaces-row-y 12 --before-state "$sw_state" --after-state "$sw_empty_state" --before-focus "$sw_bfocus" --after-focus "$sw_afocus" --app-id surf.afk.zan >/dev/null 2>"$sw_bad_err" || sw_bad_rc=$?
  sw_ok_out="$(run_py_engine verify-incognito-switch "$sw_work" "$sw_incog" --spaces-row-y 12 --before-state "$sw_state" --after-state "$sw_state" --before-focus "$sw_bfocus" --after-focus "$sw_afocus" --app-id surf.afk.zan)"
  sw_blk_out="$(run_py_engine verify-incognito-switch "$sw_work" "$sw_black" --spaces-row-y 12 --before-state "$sw_state" --after-state "$sw_state" --before-focus "$sw_bfocus" --after-focus "$sw_afocus" --app-id surf.afk.zan)"
  if [ "$sw_stay_rc" -eq 0 ] || ! grep -q "FAIL \[env-not-ready\]" "$sw_stay_err" || ! grep -q "FLAG_SECURE" "$sw_stay_err" || \
     [ "$sw_bad_rc" -eq 0 ] || ! grep -q "FAIL \[env-not-ready\]" "$sw_bad_err" || \
     ! printf '%s' "$sw_ok_out" | grep -q "incognito switch verified" || \
     ! printf '%s' "$sw_blk_out" | grep -q "secure_black_frame=true"; then
    rm -rf "$and_y_td"
    echo "ERROR: verify-incognito-switch shell test failed: stay_rc=$sw_stay_rc bad_rc=$sw_bad_rc ok_out='$sw_ok_out' blk_out='$sw_blk_out'" >&2
    exit 1
  fi
  echo "[self-test] PASS shell (android-incognito-switch-verify): missing FLAG_SECURE & empty {} state rejected ([env-not-ready]); visible & FLAG_SECURE all-black frames verified"
  ay_vis="$(PATH="$and_y_bin" MOCK_DUMPSYS_WIN='InsetsSource id=3 type=ime frame=[0,1520][1080,2400] visible=true flags= sideHint=BOTTOM' android_search_field_y "emulator-5554" 1080 2400 2>"$ay_vis_log")"
  ay_hid="$(PATH="$and_y_bin" MOCK_DUMPSYS_WIN='InsetsSource id=3 type=ime frame=[0,1520][1080,2400] visible=false flags= sideHint=BOTTOM' android_search_field_y "emulator-5554" 1080 2400 2>"$ay_hid_log")"
  ay_err="$(PATH="$and_y_bin" MOCK_ADB_RC=1 MOCK_DUMPSYS_WIN='InsetsSource id=3 type=ime frame=[0,1520][1080,2400] visible=true' android_search_field_y "emulator-5554" 1080 2400 2>"$ay_err_log")" || ay_err_rc=$?
  ay_im_err="$(PATH="$and_y_bin" MOCK_ADB_RC=0 MOCK_IM_RC=1 MOCK_DUMPSYS_WIN=$'  Window #4 Window{abc u0 InputMethod}:\n    isVisible=true isOnScreen=true mFrame=[0,1520][1080,2400]\n' MOCK_DUMPSYS_IM='mInputShown=true' android_search_field_y "emulator-5554" 1080 2400 2>"$ay_im_err_log")" || ay_im_err_rc=$?
  if [ "$ay_vis" != "833" ] || ! grep -q "search_y=833 (ime_top=1520" "$ay_vis_log" || \
     [ "$ay_hid" != "1713" ] || ! grep -q "search_y=1713 (ime_top=none" "$ay_hid_log" || \
     [ "$ay_err_rc" -ne 0 ] || [ "$ay_err" != "1713" ] || ! grep -q "dumpsys_window_rc=1" "$ay_err_log" || \
     [ "$ay_im_err_rc" -ne 0 ] || [ "$ay_im_err" != "1713" ] || ! grep -q "dumpsys_im_rc=1" "$ay_im_err_log"; then
    rm -rf "$and_y_td"
    echo "ERROR: android_search_field_y shell test failed: vis=$ay_vis hid=$ay_hid err=$ay_err err_rc=$ay_err_rc im_err=$ay_im_err im_err_rc=$ay_im_err_rc" >&2
    exit 1
  fi
  rm -rf "$and_y_td"
  echo "[self-test] PASS shell (android-search-field-y-ime): dynamic IME y (1520->833), fallback (1713), and window/im adb-failure discard verified"

  # 7. Verify --ab-summary and --coldstart-ab-spec CLI flags end-to-end (stdin + file + FAIL exit code)
  local ab_td
  ab_td="$(mktemp -d "${TMPDIR:-/tmp}/zan-sim-smoke-ab-test.XXXXXX")"
  local ab_spec_out="$ab_td/spec.json"
  bash "$0" --coldstart-ab-spec 3 > "$ab_spec_out"
  python3 - "$ab_spec_out" <<'PY'
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
assert d["pairs_per_direction"] == 3 and d["total_pairs"] == 6, d
PY
  local ab_pass_json="$ab_td/pass.json"
  local ab_fail_json="$ab_td/fail.json"
  local ab_out_json="$ab_td/out.json"
  cat > "$ab_pass_json" <<'JSON'
{
  "platform": "android",
  "a": {"label": "base", "sha": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
  "b": {"label": "cand", "sha": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"},
  "pairs": [
    {"order": "forward", "a": {"first_request_ms": 400}, "b": {"first_request_ms": 410}},
    {"order": "reverse", "a": {"first_request_ms": 410}, "b": {"first_request_ms": 420}}
  ]
}
JSON
  cat > "$ab_fail_json" <<'JSON'
{
  "platform": "android",
  "pairs": [
    {"order": "forward", "a": {"first_request_ms": 400}, "b": {"first_request_ms": 480}},
    {"order": "reverse", "a": {"first_request_ms": 410}, "b": {"first_request_ms": 490}}
  ]
}
JSON
  local ab_rev_json="$ab_td/reversal.json"
  local ab_legacy_json="$ab_td/legacy.json"
  local ab_pass_table="$ab_td/pass.txt"
  local ab_rev_out="$ab_td/reversal.txt"
  cat > "$ab_rev_json" <<'JSON'
{
  "platform": "android",
  "pairs": [
    {"order": "forward", "a": {"first_request_ms": 5000}, "b": {"first_request_ms": 2900}},
    {"order": "forward", "a": {"first_request_ms": 5000}, "b": {"first_request_ms": 3000}},
    {"order": "forward", "a": {"first_request_ms": 5000}, "b": {"first_request_ms": 4200}},
    {"order": "reverse", "a": {"first_request_ms": 5000}, "b": {"first_request_ms": 6000}},
    {"order": "reverse", "a": {"first_request_ms": 5000}, "b": {"first_request_ms": 9000}},
    {"order": "reverse", "a": {"first_request_ms": 5000}, "b": {"first_request_ms": 9100}}
  ]
}
JSON
  cat > "$ab_legacy_json" <<'JSON'
{
  "platform": "ios",
  "pairs": [
    {"a": {"first_request_ms": 400}, "b": {"first_request_ms": 410}},
    {"a": {"first_request_ms": 420}, "b": {"first_request_ms": 430}}
  ]
}
JSON
  bash "$0" --ab-summary "$ab_pass_json" --ab-format table --ab-json-out "$ab_out_json" > "$ab_pass_table"
  bash "$0" --ab-summary - --ab-format json < "$ab_pass_json" | python3 -c 'import json, sys; d=json.load(sys.stdin); dirs=d["metrics"]["first_request_ms"]["directions"]; assert d["verdict"]=="PASS" and set(dirs)=={"forward","reverse","combined"}'
  bash "$0" --ab-summary "$ab_legacy_json" --ab-format json | python3 -c 'import json, sys; d=json.load(sys.stdin); assert d["verdict"]=="PASS" and "directions" not in d["metrics"]["first_request_ms"]'
  local ab_fail_rc=0 ab_rev_rc=0
  bash "$0" --ab-summary "$ab_fail_json" --ab-format json >/dev/null 2>&1 || ab_fail_rc=$?
  bash "$0" --ab-summary "$ab_rev_json" --ab-format both > "$ab_rev_out" 2>&1 || ab_rev_rc=$?
  local ab_bad_spec_rc=0
  bash "$0" --coldstart-ab-spec 3 --ab-threshold-ms nan >/dev/null 2>&1 || ab_bad_spec_rc=$?
  local ab_empty_sum_rc=0 ab_empty_spec_rc=0
  bash "$0" --ab-summary "$ab_pass_json" --ab-threshold-ms "" >/dev/null 2>&1 || ab_empty_sum_rc=$?
  bash "$0" --coldstart-ab-spec 3 --ab-threshold-ms "" >/dev/null 2>&1 || ab_empty_spec_rc=$?
  local ab_dir_err="$ab_td/dir-out.err"
  local ab_dir_rc=0
  bash "$0" --ab-summary "$ab_pass_json" --ab-json-out "$ab_td" >/dev/null 2>"$ab_dir_err" || ab_dir_rc=$?
  if [ "$ab_fail_rc" -eq 0 ] || [ "$ab_rev_rc" -eq 0 ] || \
     ! grep -q "forward (n=1)" "$ab_pass_table" || ! grep -q "reverse (n=1)" "$ab_pass_table" || ! grep -q "combined (n=2)" "$ab_pass_table" || \
     ! grep -q "DIRECTION_REVERSAL" "$ab_rev_out" || \
     [ ! -s "$ab_out_json" ] || [ "$ab_bad_spec_rc" -eq 0 ] || \
     [ "$ab_empty_sum_rc" -eq 0 ] || [ "$ab_empty_spec_rc" -eq 0 ] || \
     [ "$ab_dir_rc" -eq 0 ] || grep -q "Traceback" "$ab_dir_err"; then
    rm -rf "$ab_td"
    echo "ERROR: --ab-summary CLI verification failed (fail_rc=$ab_fail_rc rev_rc=$ab_rev_rc bad_spec_rc=$ab_bad_spec_rc empty_sum_rc=$ab_empty_sum_rc empty_spec_rc=$ab_empty_spec_rc dir_rc=$ab_dir_rc)" >&2
    exit 1
  fi
  rm -rf "$ab_td"
  echo "[self-test] PASS shell (ab-summary-and-spec-cli): --coldstart-ab-spec, stdin/file --ab-summary, per-direction table, DIRECTION_REVERSAL fail, legacy undirected, invalid/empty threshold, and dir-write error verified"

  # 8. Extended smoke gate assertions: Sync=Off (state/log/OCR), iOS privacy snapshot (mtime/PNG/KTX1 RGBA+BGRA),
  #    bottom-line same-coordinate yellow->green tap, and strict unified artifact manifest + relaunch.txt format.
  python3 - "$0" "$TACTILE_SETTINGS_HEADER_RE" "$TACTILE_STYLE_OPTION_RE" <<'PYEXT'
import json, os, struct, subprocess, sys, tempfile, textwrap, time, zlib
from pathlib import Path

script_text = Path(sys.argv[1]).read_text(encoding="utf-8")
engine_src = script_text.split("run_py_engine_exec() {", 1)[1].split("<<'PY'\n", 1)[1].split("\nPY\n", 1)[0]

def write_png(path, w, h, bg, rects=()):
    rows = []
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            c = bg
            for x0, y0, x1, y1, rc in rects:
                if x0 <= x < x1 and y0 <= y < y1:
                    c = rc
            row.extend(c)
        rows.append(bytes(row))
    raw = b"".join(rows)
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))

with tempfile.TemporaryDirectory(prefix="zan-sim-smoke-ext-") as td:
    root = Path(td)
    eng = root / "engine.py"
    eng.write_text(engine_src, encoding="utf-8")

    def run_eng(expected_rc, label, *args, force_linux=False):
        if force_linux:
            cmd = [sys.executable, "-c", "import sys; sys.platform='linux'; exec(open(sys.argv[1]).read())", str(eng), *map(str, args)]
        else:
            cmd = [sys.executable, str(eng), *map(str, args)]
        p = subprocess.run(cmd, text=True, capture_output=True, timeout=120)
        if p.returncode != expected_rc:
            raise AssertionError(f"{label}: expected rc={expected_rc}, got {p.returncode}: {(p.stdout + p.stderr).strip()}")

    url_a, url_b = "http://10.0.2.2:18080/page-a", "http://10.0.2.2:18080/page-b"
    v1_good = {
        "version": 1,
        "spaces": [{"id": "space-work", "title": "Work", "icon_key": "briefcase", "kind": "regular", "pinned_sites": []}],
        "active_space_id": "space-work",
        "tab_snapshot": {
            "tabs": [
                {"id": "tab-1", "url": url_a, "title": "Zan Smoke Page A", "last_active_ms": 1, "space_id": "space-work"},
                {"id": "tab-2", "url": url_b, "title": "Zan Smoke Page B", "last_active_ms": 2, "space_id": "space-work"},
            ],
            "archived_tabs": [],
            "active_tab_id": "tab-2",
            "settings": {"open_to": "search", "search_engine": "google", "archive_after": "24h", "sync_feature_enabled": False},
            "next_id": 3,
        },
    }
    v1_bad = json.loads(json.dumps(v1_good))
    v1_bad["tab_snapshot"]["settings"]["sync_feature_enabled"] = True
    legacy_bad = json.loads(json.dumps(v1_bad["tab_snapshot"]))
    (root / "good.json").write_text(json.dumps(v1_good), encoding="utf-8")
    (root / "bad.json").write_text(json.dumps(v1_bad), encoding="utf-8")
    (root / "legacy_bad.json").write_text(json.dumps(legacy_bad), encoding="utf-8")
    (root / "clean.log").write_text("clean log\n", encoding="utf-8")
    (root / "empty.log").write_text("   \n", encoding="utf-8")
    (root / "activity.log").write_text("oauth2.googleapis.com\n", encoding="utf-8")
    (root / "upload.log").write_text("PATCH https://www.googleapis.com/upload/drive/v3/files/test?uploadType=media\n", encoding="utf-8")

    # Group 2: baseline verify rejects v1 sync_feature_enabled=true & oauth2/drive/upload-drive log activity
    for plat, wv in (("ios", ""), ("android", "136.0.7103.60")):
        run_eng(1, f"verify-{plat}-sync-true-activity", "verify", plat, root / "bad.json", root / "activity.log", wv,
                f"{url_a}::Zan Smoke Page A", f"{url_b}::Zan Smoke Page B", "--forbid", "/incognito", "Zan Secret Incognito", "zan-incognito")
        run_eng(1, f"verify-{plat}-upload-drive", "verify", plat, root / "good.json", root / "upload.log", wv,
                f"{url_a}::Zan Smoke Page A", f"{url_b}::Zan Smoke Page B", "--forbid", "/incognito", "Zan Secret Incognito", "zan-incognito")

    # Group 4: bottom-line same-coordinate yellow->green consecutive-row coverage
    white = (255, 255, 255)
    write_png(root / "secret.png", 128, 128, (74, 20, 140))
    write_png(root / "plain.png", 128, 128, white)
    write_png(root / "yellow.png", 300, 600, white, [(0, 471, 300, 555, (255, 214, 0))])
    write_png(root / "green.png", 300, 600, white, [(0, 471, 300, 555, (0, 200, 83))])
    write_png(root / "static.png", 300, 600, white, [(0, 370, 20, 380, (255, 214, 0)), (280, 370, 300, 380, (0, 200, 83))])
    write_png(root / "edges_y.png", 300, 600, white, [(0, 380, 10, 390, (255, 214, 0)), (290, 380, 300, 390, (255, 214, 0))])
    write_png(root / "edges_g.png", 300, 600, white, [(0, 380, 10, 390, (0, 200, 83)), (290, 380, 300, 390, (0, 200, 83))])
    write_png(root / "onerow_y.png", 300, 600, white, [(0, 362, 300, 363, (255, 214, 0))])
    write_png(root / "onerow_g.png", 300, 600, white, [(0, 362, 300, 363, (0, 200, 83))])
    for label, exp_rc, b, a, route, status, skip in (
        ("bottom-transition", 0, "yellow", "green", "", "200", 0),
        ("bottom-same-static", 1, "static", "static", "", "200", 0),
        ("bottom-no-change", 1, "yellow", "yellow", "", "200", 0),
        ("bottom-edges-only", 1, "edges_y", "edges_g", "", "200", 0),
        ("bottom-one-row", 1, "onerow_y", "onerow_g", "", "200", 0),
        ("bottom-old-line", 1, "yellow", "green", "", "200", 1),
        ("bottom-http-404", 1, "yellow", "green", "", "404", 0),
        ("bottom-wrong-route", 1, "yellow", "green", "-other", "200", 0),
    ):
        (root / "server.log").write_text(f'[mono=1.000000] 127.0.0.1 - "GET /page-a-bottom-hit{route} HTTP/1.1" {status} -\n', encoding="utf-8")
        run_eng(exp_rc, label, "verify-bottom-line-tap", root / f"{b}.png", root / f"{a}.png", root / "server.log", skip)

    # Group 3 non-darwin fail-closed
    run_eng(1, "sync-off-non-darwin-fail-closed", "verify-sync-off", root / "plain.png", root / "clean.log", "--state", root / "good.json", force_linux=True)

    # Group 1: iOS privacy snapshot (absent, covered PNG, stale PNG, purple PNG, two fresh with one leak, bad KTX small & large)
    scene = root / "Snapshots" / "sceneID:surf.afk.zan-default"
    scene.mkdir(parents=True)
    for label, exp_rc, src, age in (
        ("snap-absent", 1, None, 0),
        ("snap-covered-png", 0, "plain.png", 0),
        ("snap-stale-png", 1, "plain.png", 600),
        ("snap-purple-png", 1, "secret.png", 0),
        ("snap-bad-ktx-large", 1, bytes(16385), 0),
        ("snap-bad-ktx-small", 1, b"not a KTX", 0),
    ):
        ts = time.time() - 1.0
        target = None
        if src is not None:
            target = scene / ("bg.ktx" if isinstance(src, bytes) else "bg.png")
            target.write_bytes(src if isinstance(src, bytes) else (root / src).read_bytes())
            os.utime(target, (ts + 1.0 - age, ts + 1.0 - age))
        run_eng(exp_rc, label, "verify-ios-privacy-snapshot", root / "secret.png", root / "Snapshots", root / "out_bg.png", ts)
        if target is not None:
            target.unlink()
    # Two fresh snapshots where older one leaks purple and newer one is white -> must reject
    ts2 = time.time() - 2.0
    p_old = scene / "older.png"
    p_new = scene / "newer.png"
    p_old.write_bytes((root / "secret.png").read_bytes())
    p_new.write_bytes((root / "plain.png").read_bytes())
    os.utime(p_old, (ts2 + 0.5, ts2 + 0.5))
    os.utime(p_new, (ts2 + 1.0, ts2 + 1.0))
    run_eng(1, "snap-two-fresh-one-leak", "verify-ios-privacy-snapshot", root / "secret.png", root / "Snapshots", root / "out_bg.png", ts2)
    p_old.unlink(); p_new.unlink()

    # Group 1 & 3 Darwin-only: KTX1 RGBA/BGRA + ASTC 4x4 GPU sampling + Vision OCR strict row & Sign In checks
    if sys.platform == "darwin":
        for rgb, exp_rc in (((255, 255, 255), 0), ((74, 20, 140), 1)):
            for fmt in (0x1908, 0x80E1):
                px = bytes((rgb if fmt == 0x1908 else rgb[::-1]) + (255,)) * (128 * 128)
                head = b"\xABKTX 11\xBB\r\n\x1A\n" + struct.pack("<14I", 0x04030201, 0x1401, 1, fmt, 0x8058, 0x1908, 128, 128, 0, 0, 1, 1, 0, len(px))
                kp = scene / "sample.ktx"
                kp.write_bytes(head + px)
                run_eng(exp_rc, f"ktx1-{rgb}-{hex(fmt)}", "verify-ios-privacy-snapshot", root / "secret.png", root / "Snapshots", root / "out_ktx.png", time.time() - 1.0)
                kp.unlink()
            # ASTC 4x4 solid color block (0x93B0)
            block = bytes.fromhex("fcfdffffffffffff") + struct.pack("<4H", *(v * 257 for v in (*rgb, 255)))
            astc_data = block * (32 * 32)
            astc_head = b"\xABKTX 11\xBB\r\n\x1A\n" + struct.pack("<14I", 0x04030201, 0, 1, 0, 0x93B0, 0x1908, 128, 128, 0, 0, 1, 1, 0, len(astc_data))
            kp = scene / "astc.ktx"
            kp.write_bytes(astc_head + astc_data)
            run_eng(exp_rc, f"ktx1-astc4x4-{rgb}", "verify-ios-privacy-snapshot", root / "secret.png", root / "Snapshots", root / "out_astc.png", time.time() - 1.0)
            kp.unlink()
        swift_labels = root / "labels.swift"
        swift_labels.write_text(textwrap.dedent("""
            import AppKit
            let outDir = CommandLine.arguments[1]
            for (name, rows) in [
              ("off", ["Settings", "Sync    Off"]),
              ("spaced", ["Settings", "Sync                     Off"]),
              ("on", ["Settings", "Sync    On"]),
              ("other", ["Settings", "Sync    On", "Notifications    Off"]),
              ("onFootnote", ["Settings", "Sync    On", "Sync is off by default."]),
              ("onOff", ["Settings", "Sync    On", "Sync    Off"]),
              ("split", ["Settings", "Sync    Off", "Sign in", "with Google"]),
              ("banner", ["Settings", "Sync    Off", "Sign in with Google"]),
              ("sign", ["Settings", "Sync    Off", "Sign In"]),
            ] {
              let im = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: 960, pixelsHigh: 1500, bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
              NSGraphicsContext.saveGraphicsState()
              NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: im)
              NSColor.white.setFill()
              NSBezierPath(rect: NSRect(x: 0, y: 0, width: 960, height: 1500)).fill()
              for (i, s) in rows.enumerated() {
                (s as NSString).draw(at: NSPoint(x: 80, y: 1300 - 170 * i), withAttributes: [.font: NSFont.systemFont(ofSize: 62), .foregroundColor: NSColor.black])
              }
              NSGraphicsContext.restoreGraphicsState()
              try im.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: outDir + "/" + name + ".png"))
            }
        """), encoding="utf-8")
        subprocess.run(["swift", str(swift_labels), str(root)], check=True, timeout=90)
        for label, exp_rc, png_name, log_name, state_name in (
            ("ocr-valid", 0, "off", "clean", "good"),
            ("ocr-spaced", 0, "spaced", "clean", "good"),
            ("ocr-v1-true", 1, "off", "clean", "bad"),
            ("ocr-legacy-true", 1, "off", "clean", "legacy_bad"),
            ("ocr-empty-log", 1, "off", "empty", "good"),
            ("ocr-activity", 1, "off", "activity", "good"),
            ("ocr-upload-drive", 1, "off", "upload", "good"),
            ("ocr-sync-on", 1, "on", "clean", "good"),
            ("ocr-sync-on-other-off", 1, "other", "clean", "good"),
            ("ocr-on-footnote", 1, "onFootnote", "clean", "good"),
            ("ocr-on-and-off", 1, "onOff", "clean", "good"),
            ("ocr-split-signin", 1, "split", "clean", "good"),
            ("ocr-inline-signin", 1, "banner", "clean", "good"),
            ("ocr-sign-in", 1, "sign", "clean", "good"),
        ):
            run_eng(exp_rc, label, "verify-sync-off", root / f"{png_name}.png", root / f"{log_name}.log", "--state", root / f"{state_name}.json")

    # Exact 25% width boundary without integer floor rounding (4 * row_trans >= bw)
    (root / "server.log").write_text('[mono=1.000000] 127.0.0.1 - "GET /page-a-bottom-hit HTTP/1.1" 200 -\n', encoding="utf-8")
    for bw_test, under_cols, exact_cols in ((300, 74, 75), (301, 75, 76), (393, 98, 99)):
        write_png(root / "w_b_u.png", bw_test, 100, (255, 255, 255), [(0, 70, under_cols, 90, (255, 214, 0))])
        write_png(root / "w_a_u.png", bw_test, 100, (255, 255, 255), [(0, 70, under_cols, 90, (0, 200, 83))])
        run_eng(1, f"bottom-width-{bw_test}-under-{under_cols}", "verify-bottom-line-tap", root / "w_b_u.png", root / "w_a_u.png", root / "server.log", 0)
        write_png(root / "w_b_e.png", bw_test, 100, (255, 255, 255), [(0, 70, exact_cols, 90, (255, 214, 0))])
        write_png(root / "w_a_e.png", bw_test, 100, (255, 255, 255), [(0, 70, exact_cols, 90, (0, 200, 83))])
        run_eng(0, f"bottom-width-{bw_test}-exact-{exact_cols}", "verify-bottom-line-tap", root / "w_b_e.png", root / "w_a_e.png", root / "server.log", 0)
    # Pre-tap yellow-bar visibility gate with tap-point band & neighborhood coverage
    run_eng(0, "bottom-visible-yellow-pass", "verify-bottom-line-visible", root / "w_b_e.png", 40, 80, 393, 100)
    write_png(root / "midpage_blue.png", 200, 400, (11, 61, 145))
    run_eng(1, "bottom-visible-blue-midpage-fail", "verify-bottom-line-visible", root / "midpage_blue.png", 100, 350, 200, 400)
    write_png(root / "bottom_peek_below_tap.png", 393, 852, (11, 61, 145), [(0, 792, 393, 800, (255, 214, 0))])
    run_eng(1, "bottom-visible-peeking-below-tap-fail", "verify-bottom-line-visible", root / "bottom_peek_below_tap.png", 196, 766, 393, 852)
    write_png(root / "bottom_text_on_tap.png", 393, 852, (11, 61, 145), [
        (0, 730, 393, 810, (255, 214, 0)),
        (188, 762, 193, 770, (17, 17, 17)),
        (198, 762, 203, 770, (17, 17, 17)),
    ])
    run_eng(0, "bottom-visible-text-overlay-on-tap-pass", "verify-bottom-line-visible", root / "bottom_text_on_tap.png", 196, 766, 393, 852)
    write_png(root / "bottom_left_only_yellow.png", 393, 852, (11, 61, 145), [(0, 730, 120, 810, (255, 214, 0))])
    run_eng(1, "bottom-visible-off-target-blue-fail", "verify-bottom-line-visible", root / "bottom_left_only_yellow.png", 320, 766, 393, 852)

    # Group 5: unified artifact manifest & strict relaunch.txt with single-mutation summary tests
    good_relaunch = 'PASS: relaunch_first_200_ms=125 (server HTTP 200 request confirmed for /page-b: [mono=1.000] 127.0.0.1 - "GET /page-b HTTP/1.1" 200 -)\n'
    def mk_custom_png(w, h, raw_bytes, corrupt_crc=False):
        def chunk(tag, data, bad_crc=False):
            crc = zlib.crc32(tag + data) & 0xFFFFFFFF
            if bad_crc:
                crc ^= 1
            return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)
        ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
        return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw_bytes), bad_crc=corrupt_crc) + chunk(b"IEND", b"")

    empty_idat_png = mk_custom_png(4, 4, b"")
    bad_crc_png = mk_custom_png(4, 4, (b"\x00" + b"\xff\xff\xff" * 4) * 4, corrupt_crc=True)
    bad_filter5_png = mk_custom_png(4, 4, (b"\x05" + b"\xff\xff\xff" * 4) * 4)
    height_mismatch_png = mk_custom_png(4, 5, (b"\x00" + b"\xff\xff\xff" * 4) * 4)

    def populate_valid_round(d: Path, plat: str):
        d.mkdir(parents=True, exist_ok=True)
        req = [
            "relaunch.txt", "smoke-server.log", "mobile_state.json", "mobile_state.after-relaunch.json",
            "mobile_state.open-to-spaces.json",
            f"{plat}-01b-settings-sync-off.png", f"{plat}-02a-page-a-bottom.png",
            f"{plat}-02b-page-a-bottom-tapped.png", f"{plat}-06-after-relaunch.png",
            f"{plat}-07-open-to-spaces.png",
        ] + (["ios-05-incognito.png", "ios-05b-incognito-background.png", "ios-coldstart.log", "ios-sim.log", "ios-relaunch.log", "ios-open-to-spaces.log"]
             if plat == "ios" else ["android-coldstart-logcat.log", "android-logcat.log", "android-relaunch-logcat.log", "android-open-to-spaces-logcat.log"])
        for rel in req:
            if rel.endswith(".png"):
                (d / rel).write_bytes((root / "plain.png").read_bytes())
            elif rel == "relaunch.txt":
                (d / rel).write_text(good_relaunch, encoding="utf-8")
            elif rel.endswith(".json"):
                (d / rel).write_bytes((root / "good.json").read_bytes())
            else:
                (d / rel).write_text("clean\n", encoding="utf-8")

    def mutate_round(d: Path, plat: str, case: str):
        p06 = d / f"{plat}-06-after-relaunch.png"
        if case == "missing-06":
            p06.unlink()
        elif case == "missing-02a":
            (d / f"{plat}-02a-page-a-bottom.png").unlink()
        elif case == "truncated-24b-png":
            p06.write_bytes((root / "plain.png").read_bytes()[:24])
        elif case == "empty-idat-png":
            p06.write_bytes(empty_idat_png)
        elif case == "bad-crc-png":
            p06.write_bytes(bad_crc_png)
        elif case == "invalid-filter5-png":
            p06.write_bytes(bad_filter5_png)
        elif case == "height-mismatch-png":
            p06.write_bytes(height_mismatch_png)
        elif case == "suffix-fail":
            (d / "relaunch.txt").write_text(good_relaunch.strip() + "FAIL\n", encoding="utf-8")
        elif case == "wrong-404":
            (d / "relaunch.txt").write_text("PASS: relaunch_first_200_ms=82 (GET /wrong 404)\n", encoding="utf-8")
        elif case == "status-2000":
            (d / "relaunch.txt").write_text('PASS: relaunch_first_200_ms=82 ([mono=1.000] 127.0.0.1 - "GET /page-b HTTP/1.1" 2000 -)\n', encoding="utf-8")
        elif case == "status-200OK":
            (d / "relaunch.txt").write_text('PASS: relaunch_first_200_ms=82 ([mono=1.000] 127.0.0.1 - "GET /page-b HTTP/1.1" 200OK -)\n', encoding="utf-8")

    neg_cases = (
        "missing-06", "missing-02a", "truncated-24b-png", "empty-idat-png",
        "bad-crc-png", "invalid-filter5-png", "height-mismatch-png",
        "suffix-fail", "wrong-404", "status-2000", "status-200OK",
    )
    for plat in ("ios", "android"):
        d = root / f"art-{plat}"
        populate_valid_round(d, plat)
        run_eng(0, f"artifacts-{plat}-complete", "verify-required-artifacts", plat, d)
        for case in neg_cases:
            populate_valid_round(d, plat)
            mutate_round(d, plat, case)
            run_eng(1, f"artifacts-{plat}-{case}", "verify-required-artifacts", plat, d)

    # Single-mutation summarize-rounds tests (shared single-source engine)
    sroot = root / "sum-check"
    r1 = sroot / "round-1"
    populate_valid_round(r1, "ios")
    (sroot / "summary.json").write_text('{"rounds":[],"rounds_passed":0}', encoding="utf-8")
    run_eng(0, "summary-valid", "summarize-rounds", sroot, "ios", "0")
    for case in neg_cases:
        populate_valid_round(r1, "ios")
        (sroot / "summary.json").write_text('{"rounds":[],"rounds_passed":0}', encoding="utf-8")
        mutate_round(r1, "ios", case)
        run_eng(1, f"summary-{case}", "summarize-rounds", sroot, "ios", "0")

    # Group 6: Relaunch Page B painted-content hard gate (RGB + opaque RGBA pass; blank white, blue Page A, transparent RGBA, and corrupt fail)
    def write_rgba_png(path, w, h, rgba):
        raw = b"".join(b"\x00" + bytes(rgba) * w for _ in range(h))
        def chunk(tag, data):
            return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
        Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))

    write_png(root / "relaunch_green.png", 200, 400, (14, 107, 62))
    write_rgba_png(root / "relaunch_green_rgba_opaque.png", 200, 400, (14, 107, 62, 255))
    write_rgba_png(root / "relaunch_green_rgba_transparent.png", 200, 400, (14, 107, 62, 0))
    write_rgba_png(root / "relaunch_green_rgba_semi.png", 200, 400, (14, 107, 62, 80))
    write_png(root / "relaunch_white.png", 200, 400, (255, 255, 255))
    write_png(root / "relaunch_blue.png", 200, 400, (11, 61, 145))
    run_eng(0, "relaunch-paint-green-rgb", "verify-relaunch-paint", root / "relaunch_green.png")
    run_eng(0, "relaunch-paint-green-rgba-opaque", "verify-relaunch-paint", root / "relaunch_green_rgba_opaque.png")
    run_eng(1, "relaunch-paint-green-rgba-transparent", "verify-relaunch-paint", root / "relaunch_green_rgba_transparent.png")
    run_eng(1, "relaunch-paint-green-rgba-semi", "verify-relaunch-paint", root / "relaunch_green_rgba_semi.png")
    run_eng(1, "relaunch-paint-white", "verify-relaunch-paint", root / "relaunch_white.png")
    run_eng(1, "relaunch-paint-blue", "verify-relaunch-paint", root / "relaunch_blue.png")
    (root / "relaunch_trunc.png").write_bytes((root / "relaunch_green.png").read_bytes()[:24])
    run_eng(1, "relaunch-paint-truncated", "verify-relaunch-paint", root / "relaunch_trunc.png")
    write_rgba_png(root / "bottom_yellow_transparent.png", 200, 400, (255, 214, 0, 0))
    run_eng(1, "bottom-visible-transparent-rgba-fail", "verify-bottom-line-visible", root / "bottom_yellow_transparent.png", 100, 350, 200, 400)

    # Group 7: Android native crash strict allowlist + cross-PID attribution checks
    bt_crash_log = (
        "12-30 01:15:10.123  1331  1350 F libc    : Fatal signal 6 (SIGABRT), code -1 (SI_QUEUE) in tid 1350 (bt_stack), pid 1331 (droid.bluetooth)\n"
        "12-30 01:15:10.200  1999  1999 F DEBUG   : *** *** *** *** *** *** *** *** *** *** *** *** *** *** *** ***\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : Cmdline: com.android.bluetooth\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : pid: 1331, tid: 1350, name: bt_stack  >>> com.android.bluetooth <<<\n"
        "12-30 01:15:10.202  1999  1999 F DEBUG   : signal 6 (SIGABRT), code -1 (SI_QUEUE), fault addr --------\n"
    )
    app_libc_crash_log = (
        "12-30 01:15:10.123  5400  5410 F libc    : Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR) in tid 5410 (RenderThread), pid 5400 (surf.afk.zan)\n"
    )
    trunc_sandbox_libc_log = (
        "12-30 01:15:10.123  5400  5410 F libc    : Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR) in tid 5410 (CrRendererMain), pid 5400 (dboxed_process0)\n"
    )
    unknown_proc_libc_log = (
        "12-30 01:15:10.123  5400  5410 F libc    : Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR) in tid 5410 (worker), pid 5400 (<unknown>)\n"
    )
    webview_sandbox_debug_log = (
        "12-30 01:15:10.200  1999  1999 F DEBUG   : *** *** *** *** *** *** *** *** *** *** *** *** *** *** *** ***\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : Cmdline: com.google.android.webview:sandboxed_process0:org.chromium.content.app.SandboxedProcessService0:0\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : pid: 5401, tid: 5411, name: CrRendererMain  >>> com.google.android.webview:sandboxed_process0:org.chromium.content.app.SandboxedProcessService0:0 <<<\n"
        "12-30 01:15:10.202  1999  1999 F DEBUG   : signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x0\n"
    )
    app_debug_crash_log = (
        "12-30 01:15:10.200  1999  1999 F DEBUG   : *** *** *** *** *** *** *** *** *** *** *** *** *** *** *** ***\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : pid: 5400, tid: 5410, name: RenderThread  >>> surf.afk.zan:sandboxed_process0 <<<\n"
        "12-30 01:15:10.202  1999  1999 F DEBUG   : signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x0\n"
    )
    conflicting_pid_cmdline_log = (
        "12-30 01:15:10.123  1331  1350 F libc    : Fatal signal 6 (SIGABRT), code -1 (SI_QUEUE) in tid 1350 (bt_stack), pid 1331 (droid.bluetooth)\n"
        "12-30 01:15:10.200  1999  1999 F DEBUG   : *** *** *** *** *** *** *** *** *** *** *** *** *** *** *** ***\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : Cmdline: surf.afk.zan\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : pid: 1331, tid: 1350, name: bt_stack  >>> com.android.bluetooth <<<\n"
        "12-30 01:15:10.202  1999  1999 F DEBUG   : signal 6 (SIGABRT), code -1 (SI_QUEUE), fault addr --------\n"
    )
    next_banner_unattributed_log = (
        "12-30 01:15:10.200  1999  1999 F DEBUG   : *** *** *** *** *** *** *** *** *** *** *** *** *** *** *** ***\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : Cmdline: com.android.bluetooth\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : pid: 1331, tid: 1350, name: bt_stack  >>> com.android.bluetooth <<<\n"
        "12-30 01:15:10.202  1999  1999 F DEBUG   : *** *** *** *** *** *** *** *** *** *** *** *** *** *** *** ***\n"
        "12-30 01:15:10.203  1999  1999 F DEBUG   : signal 6 (SIGABRT), code -1 (SI_QUEUE), fault addr --------\n"
    )
    unattributed_debug_log = (
        "12-30 01:15:10.202  1999  1999 F DEBUG   : signal 6 (SIGABRT), code -1 (SI_QUEUE), fault addr --------\n"
    )
    interleave_50 = "".join(
        f"12-30 01:15:10.{300 + k:03d}  4000  4001 I Other   : noise line {k}\n"
        for k in range(50)
    )
    bt_crash_interleaved_log = (
        "12-30 01:15:10.123  1331  1350 F libc    : Fatal signal 6 (SIGABRT), code -1 (SI_QUEUE) in tid 1350 (bt_stack), pid 1331 (droid.bluetooth)\n"
        "12-30 01:15:10.200  1999  1999 F DEBUG   : *** *** *** *** *** *** *** *** *** *** *** *** *** *** *** ***\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : Cmdline: com.android.bluetooth\n"
        + interleave_50
        + "12-30 01:15:10.401  1999  1999 F DEBUG   : pid: 1331, tid: 1350, name: bt_stack  >>> com.android.bluetooth <<<\n"
        + "12-30 01:15:10.402  1999  1999 F DEBUG   : signal 6 (SIGABRT), code -1 (SI_QUEUE), fault addr --------\n"
    )
    conflicting_interleaved_log = (
        "12-30 01:15:10.123  1331  1350 F libc    : Fatal signal 6 (SIGABRT), code -1 (SI_QUEUE) in tid 1350 (bt_stack), pid 1331 (droid.bluetooth)\n"
        "12-30 01:15:10.200  1999  1999 F DEBUG   : *** *** *** *** *** *** *** *** *** *** *** *** *** *** *** ***\n"
        "12-30 01:15:10.201  1999  1999 F DEBUG   : Cmdline: surf.afk.zan\n"
        + interleave_50
        + "12-30 01:15:10.401  1999  1999 F DEBUG   : pid: 1331, tid: 1350, name: bt_stack  >>> com.android.bluetooth <<<\n"
        + "12-30 01:15:10.402  1999  1999 F DEBUG   : signal 6 (SIGABRT), code -1 (SI_QUEUE), fault addr --------\n"
    )
    for cname, plat_c, wv_c, ltxt, exp_rc in (
        ("android-unrelated-bluetooth-crash", "android", "136.0.7103.60", bt_crash_log, 0),
        ("android-unrelated-bluetooth-interleaved-50", "android", "136.0.7103.60", bt_crash_interleaved_log, 0),
        ("ios-never-exempt-bluetooth-crash", "ios", "", bt_crash_log, 1),
        ("android-app-libc-sigsegv", "android", "136.0.7103.60", app_libc_crash_log, 1),
        ("android-trunc-dboxed-process0", "android", "136.0.7103.60", trunc_sandbox_libc_log, 1),
        ("android-unknown-proc-libc", "android", "136.0.7103.60", unknown_proc_libc_log, 1),
        ("android-webview-sandbox-debug", "android", "136.0.7103.60", webview_sandbox_debug_log, 1),
        ("android-app-debug-sandboxed-sigsegv", "android", "136.0.7103.60", app_debug_crash_log, 1),
        ("android-conflicting-pid-cmdline", "android", "136.0.7103.60", conflicting_pid_cmdline_log, 1),
        ("android-conflicting-pid-cmdline-interleaved-50", "android", "136.0.7103.60", conflicting_interleaved_log, 1),
        ("android-next-banner-unattributed", "android", "136.0.7103.60", next_banner_unattributed_log, 1),
        ("android-unattributed-debug-sigabrt", "android", "136.0.7103.60", unattributed_debug_log, 1),
    ):
        lp = root / f"{cname}.log"
        lp.write_text(ltxt, encoding="utf-8")
        run_eng(exp_rc, cname, "verify", plat_c, root / "good.json", lp, wv_c,
                f"{url_a}::Zan Smoke Page A", f"{url_b}::Zan Smoke Page B",
                "--forbid", "/incognito", "Zan Secret Incognito", "zan-incognito")

    # Group 8: verify-sync-off exit code 20 (only Settings not open) vs 1 (confirmed violation)
    if sys.platform == "darwin":
        swift_spaces = root / "spaces_only.swift"
        swift_spaces.write_text(textwrap.dedent("""
            import AppKit
            let outPath = CommandLine.arguments[1]
            let im = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: 960, pixelsHigh: 1500, bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
            NSGraphicsContext.saveGraphicsState()
            NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: im)
            NSColor.white.setFill()
            NSBezierPath(rect: NSRect(x: 0, y: 0, width: 960, height: 1500)).fill()
            for (i, s) in ["Work", "No tabs in Work"].enumerated() {
              (s as NSString).draw(at: NSPoint(x: 80, y: 1300 - 170 * i), withAttributes: [.font: NSFont.systemFont(ofSize: 62), .foregroundColor: NSColor.black])
            }
            NSGraphicsContext.restoreGraphicsState()
            try im.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: outPath))
        """), encoding="utf-8")
        subprocess.run(["swift", str(swift_spaces), str(root / "spaces_only.png")], check=True, timeout=90)
        run_eng(20, "ocr-spaces-not-open-retryable", "verify-sync-off", root / "spaces_only.png", root / "clean.log")
        run_eng(1, "ocr-spaces-with-oauth-hard-fail", "verify-sync-off", root / "spaces_only.png", root / "activity.log")
        run_eng(1, "ocr-settings-sync-on-hard-fail", "verify-sync-off", root / "on.png", root / "clean.log")

    # Group 8: Open To = Spaces cold-start verifier (blank white rejected, empty tabs rejected, Open To row structure)
    v1_spaces = json.loads(json.dumps(v1_good))
    v1_spaces["tab_snapshot"]["settings"]["open_to"] = "spaces"
    spaces_state = root / "state_open_to_spaces.json"
    spaces_state.write_text(json.dumps(v1_spaces), encoding="utf-8")
    v1_spaces_empty = json.loads(json.dumps(v1_spaces))
    v1_spaces_empty["tab_snapshot"]["tabs"] = []
    v1_spaces_empty["tab_snapshot"]["active_tab_id"] = ""
    spaces_empty_state = root / "state_open_to_spaces_empty.json"
    spaces_empty_state.write_text(json.dumps(v1_spaces_empty), encoding="utf-8")
    srv_clean = root / "srv_dod3_clean.log"
    srv_clean.write_text('[mono=1.0] 127.0.0.1 - "GET /page-b HTTP/1.1" 200 -\n', encoding="utf-8")
    srv_hit = root / "srv_dod3_hit.log"
    srv_hit.write_text('[mono=1.0] 127.0.0.1 - "GET /page-b HTTP/1.1" 200 -\n[mono=2.0] 127.0.0.1 - "GET /page-b HTTP/1.1" 200 -\n', encoding="utf-8")
    dod3_tabs = [f"{url_a}::Zan Smoke Page A", f"{url_b}::Zan Smoke Page B", "--forbid", "/incognito", "Zan Secret Incognito", "zan-incognito"]
    run_eng(1, "open-to-spaces-blank-white-fail", "verify-open-to-spaces", "ios", spaces_state, root / "clean.log", srv_clean, 1, root / "relaunch_white.png", "", *dod3_tabs)
    run_eng(1, "open-to-spaces-green-page-fail", "verify-open-to-spaces", "ios", spaces_state, root / "clean.log", srv_clean, 1, root / "relaunch_green.png", "", *dod3_tabs)
    if sys.platform == "darwin":
        swift_dod3 = root / "mk_dod3.swift"
        swift_dod3.write_text(textwrap.dedent("""\
            import AppKit
            func draw(_ path: String, _ items: [(CGFloat, CGFloat, String)]) throws {
              let im = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: 960, pixelsHigh: 1500, bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
              NSGraphicsContext.saveGraphicsState()
              NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: im)
              NSColor.white.setFill()
              NSBezierPath(rect: NSRect(x: 0, y: 0, width: 960, height: 1500)).fill()
              for (x, y, s) in items {
                (s as NSString).draw(at: NSPoint(x: x, y: y), withAttributes: [.font: NSFont.systemFont(ofSize: 54), .foregroundColor: NSColor.black])
              }
              NSGraphicsContext.restoreGraphicsState()
              try im.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: path))
            }
            let d = CommandLine.arguments[1]
            try draw(d + "/spaces_restored.png", [(60, 1340, "Work"), (340, 1340, "Design"), (620, 1340, "Personal"), (120, 1020, "Zan Smoke Page B")])
            try draw(d + "/open_to_valid.png", [(360, 1340, "Open To"), (80, 1140, "Last Page"), (80, 980, "Spaces")])
            try draw(d + "/open_to_bad_subtext.png", [(360, 1340, "Open To"), (80, 1140, "Last Page"), (80, 980, "Manage Spaces")])
            try draw(d + "/settings_lt_chevron.png", [(60, 1340, "< Settings"), (80, 1140, "Style Standard")])
            try draw(d + "/settings_guillemet_chevron.png", [(60, 1340, "‹ Settings"), (80, 1140, "Style Standard")])
            try draw(d + "/settings_plain.png", [(60, 1340, "Settings"), (80, 1140, "Style Standard")])
            try draw(d + "/settings_subtext.png", [(60, 1340, "About Settings"), (80, 1140, "Style Standard")])
            try draw(d + "/style_tactile_option.png", [(60, 1340, "< Style"), (80, 1140, "Standard"), (80, 980, "Tactile")])
            try draw(d + "/style_tactile_subtext.png", [(60, 1340, "< Settings"), (80, 1140, "Style Tactile")])
        """), encoding="utf-8")
        subprocess.run(["swift", str(swift_dod3), str(root)], check=True, timeout=90)
        run_eng(0, "open-to-spaces-pass", "verify-open-to-spaces", "ios", spaces_state, root / "clean.log", srv_clean, 1, root / "spaces_restored.png", "", *dod3_tabs)
        run_eng(1, "open-to-spaces-page-b-request-fail", "verify-open-to-spaces", "ios", spaces_state, root / "clean.log", srv_hit, 1, root / "spaces_restored.png", "", *dod3_tabs)
        run_eng(1, "open-to-spaces-empty-tabs-fail", "verify-open-to-spaces", "ios", spaces_empty_state, root / "clean.log", srv_clean, 1, root / "spaces_restored.png", "", *dod3_tabs)
        run_eng(1, "open-to-spaces-wrong-state-fail", "verify-open-to-spaces", "ios", root / "good.json", root / "clean.log", srv_clean, 1, root / "spaces_restored.png", "", *dod3_tabs)
        run_eng(0, "open-to-subpage-valid-tap", "find-open-to-spaces-tap", root / "open_to_valid.png", 402, 874)
        run_eng(20, "open-to-subpage-reject-subtext", "find-open-to-spaces-tap", root / "open_to_bad_subtext.png", 402, 874)
        tactile_settings_hdr_re, tactile_style_opt_re = sys.argv[2], sys.argv[3]
        run_eng(0, "tactile-settings-hdr-lt-chevron", "find-ocr-tap", root / "settings_lt_chevron.png", 402, 874, tactile_settings_hdr_re)
        run_eng(0, "tactile-settings-hdr-guillemet-chevron", "find-ocr-tap", root / "settings_guillemet_chevron.png", 402, 874, tactile_settings_hdr_re)
        run_eng(0, "tactile-settings-hdr-plain", "find-ocr-tap", root / "settings_plain.png", 402, 874, tactile_settings_hdr_re)
        run_eng(20, "tactile-settings-hdr-reject-subtext", "find-ocr-tap", root / "settings_subtext.png", 402, 874, tactile_settings_hdr_re)
        run_eng(0, "tactile-style-option-match", "find-ocr-tap", root / "style_tactile_option.png", 402, 874, tactile_style_opt_re)
        run_eng(20, "tactile-style-option-reject-summary-row", "find-ocr-tap", root / "style_tactile_subtext.png", 402, 874, tactile_style_opt_re)
        # Group 9: --tactile mode engine helpers (check-ui-style, ocr-assert rc=0/1/2/3, diff-region RGBA alpha, check-space-emoji, check-tactile-log, write-tactile-summary)
        v1_tactile = json.loads(json.dumps(v1_good))
        v1_tactile["tab_snapshot"]["settings"]["ui_style"] = "tactile"
        tac_state = root / "state_tactile.json"
        tac_state.write_text(json.dumps(v1_tactile), encoding="utf-8")
        run_eng(0, "tactile-ui-style-pass", "check-ui-style", tac_state, "tactile", "after cold relaunch")
        run_eng(1, "tactile-ui-style-wrong-fail", "check-ui-style", root / "good.json", "tactile")
        run_eng(0, "tactile-ocr-assert-pass", "ocr-assert", root / "spaces_restored.png", "--must", r"\bwork\b", "--forbid", "ERR_CLEARTEXT_NOT_PERMITTED")
        run_eng(1, "tactile-ocr-assert-missing-fail", "ocr-assert", root / "spaces_restored.png", "--must", r"find\s+in\s+page")
        run_eng(2, "tactile-ocr-assert-forbid-precedence-rc2", "ocr-assert", root / "spaces_restored.png", "--must", r"find\s+in\s+page", "--forbid", r"\bwork\b")
        run_eng(3, "tactile-ocr-assert-missing-file-rc3", "ocr-assert", root / "does_not_exist.png", "--must", r"\bwork\b")
        # Cache dir occupied by regular file -> must fall back cleanly to swift interpreter without FileExistsError
        blocked_tmp = root / "blocked_ocr_tmp"
        blocked_tmp.mkdir()
        (blocked_tmp / f"zan-sim-smoke-ocr-{os.getuid()}").write_text("occupied", encoding="utf-8")
        blocked_env = dict(os.environ, TMPDIR=str(blocked_tmp))
        p_fb = subprocess.run(
            [sys.executable, str(eng), "ocr-assert", str(root / "spaces_restored.png"), "--must", r"\bwork\b"],
            text=True, capture_output=True, env=blocked_env, timeout=120,
        )
        assert p_fb.returncode == 0, f"tactile-ocr-assert-cache-file-collision-fallback: expected rc=0, got {p_fb.returncode}: {(p_fb.stdout + p_fb.stderr).strip()}"
        run_eng(0, "tactile-diff-region-changed-pass", "diff-region", root / "relaunch_white.png", root / "relaunch_green.png", "0.20", "0.80", "0.02")
        run_eng(1, "tactile-diff-region-identical-fail", "diff-region", root / "relaunch_white.png", root / "relaunch_white.png", "0.20", "0.80", "0.02")
        # RGBA alpha-compositing: transparent black (0,0,0,0) over white == white -> 0% diff (must FAIL)
        def write_rgba_solid(path, w, h, rgba):
            def _ck(ct, data):
                return struct.pack(">I", len(data)) + ct + data + struct.pack(">I", zlib.crc32(ct + data) & 0xFFFFFFFF)
            ih = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
            row = b"\x00" + bytes(rgba) * w
            Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + _ck(b"IHDR", ih) + _ck(b"IDAT", zlib.compress(row * h)) + _ck(b"IEND", b""))
        rgba_white = root / "rgba_white.png"
        rgba_trans_black = root / "rgba_trans_black.png"
        write_rgba_solid(rgba_white, 40, 40, (255, 255, 255, 255))
        write_rgba_solid(rgba_trans_black, 40, 40, (0, 0, 0, 0))
        run_eng(1, "tactile-diff-region-transparent-black-vs-white-fail", "diff-region", rgba_white, rgba_trans_black, "0.10", "0.90", "0.02")
        # Space emoji transition proof: briefcase -> 🚀 passes; unchanged/non-str/wrong-char/duplicate-id all fail
        v1_emoji = json.loads(json.dumps(v1_tactile))
        v1_emoji["spaces"][0]["icon_key"] = "\U0001f680"
        emoji_state = root / "state_emoji.json"
        emoji_state.write_text(json.dumps(v1_emoji), encoding="utf-8")
        run_eng(0, "tactile-space-emoji-transition-pass", "check-space-emoji", tac_state, emoji_state, "space-work")
        run_eng(1, "tactile-space-emoji-unchanged-ascii-fail", "check-space-emoji", tac_state, tac_state, "space-work")
        run_eng(1, "tactile-space-emoji-unchanged-rocket-fail", "check-space-emoji", emoji_state, emoji_state, "space-work")
        for bad_lbl, bad_val in [
            ("non-str-list", ["\U0001f353"]),
            ("cjk-han", "\u6c49"),
            ("zwsp", "\u200b"),
            ("unexpected-fox", "\U0001f98a"),
        ]:
            v_bad = json.loads(json.dumps(v1_tactile))
            v_bad["spaces"][0]["icon_key"] = bad_val
            p_bad = root / f"state_bad_{bad_lbl}.json"
            p_bad.write_text(json.dumps(v_bad), encoding="utf-8")
            run_eng(1, f"tactile-space-emoji-{bad_lbl}-fail", "check-space-emoji", tac_state, p_bad, "space-work")
        v_dup = json.loads(json.dumps(v1_emoji))
        v_dup["spaces"].append({"id": "space-work", "title": "Work Dup", "icon_key": "\U0001f680"})
        p_dup = root / "state_dup_work.json"
        p_dup.write_text(json.dumps(v_dup), encoding="utf-8")
        run_eng(1, "tactile-space-emoji-duplicate-id-fail", "check-space-emoji", tac_state, p_dup, "space-work")
        # adb reverse column-2 device-side match helper: host-only port must not match, device-side port must match
        rev_host_only = subprocess.run(
            ["bash", "-c", 'eval "$(sed -n "/^adb_reverse_list_has_device_port()/,/^}/p" "$1")"; printf "emulator-5554 tcp:41234 tcp:43210\\n" | adb_reverse_list_has_device_port 43210', "_", sys.argv[1]],
            capture_output=True, text=True,
        )
        assert rev_host_only.returncode == 1, f"host-only port should not match device column: rc={rev_host_only.returncode}"
        rev_dev_hit = subprocess.run(
            ["bash", "-c", 'eval "$(sed -n "/^adb_reverse_list_has_device_port()/,/^}/p" "$1")"; printf "emulator-5554 tcp:41234 tcp:43210\\n" | adb_reverse_list_has_device_port 41234', "_", sys.argv[1]],
            capture_output=True, text=True,
        )
        assert rev_dev_hit.returncode == 0, f"device-side port should match column 2: rc={rev_dev_hit.returncode}"
        # query_ios_logical_display_size: prints valid dims then exits 7 must fail; exits 0 must pass
        fake_axe_fail = root / "fake_axe_fail.sh"
        fake_axe_fail.write_text("#!/usr/bin/env bash\necho 'Display 1: 402x874'\nexit 7\n", encoding="utf-8")
        fake_axe_fail.chmod(0o755)
        fake_axe_ok = root / "fake_axe_ok.sh"
        fake_axe_ok.write_text("#!/usr/bin/env bash\necho 'Display 1: 402x874'\nexit 0\n", encoding="utf-8")
        fake_axe_ok.chmod(0o755)
        axe_helper_loader = 'set -euo pipefail; eval "$(sed -n "/^run_with_timeout()/,/^}/p" "$1")"; eval "$(sed -n "/^query_ios_logical_display_size()/,/^}/p" "$1")"; query_ios_logical_display_size "$2" "FAKE-UDID"'
        axe_fail_res = subprocess.run(["bash", "-c", axe_helper_loader, "_", sys.argv[1], str(fake_axe_fail)], capture_output=True, text=True)
        assert axe_fail_res.returncode == 1, f"axe displays exit 7 after printing dims must fail: rc={axe_fail_res.returncode} out={axe_fail_res.stdout} err={axe_fail_res.stderr}"
        axe_ok_res = subprocess.run(["bash", "-c", axe_helper_loader, "_", sys.argv[1], str(fake_axe_ok)], capture_output=True, text=True)
        assert axe_ok_res.returncode == 0 and axe_ok_res.stdout.strip() == "402 874", f"axe displays exit 0 must return 402 874: rc={axe_ok_res.returncode} out={axe_ok_res.stdout} err={axe_ok_res.stderr}"
        # Tactile fatal log scan: multi-line Android FATAL EXCEPTION, empty log, iOS Fatal error all fail; clean passes
        and_multiline_fatal = root / "and_multiline_fatal.log"
        and_multiline_fatal.write_text(
            "12-30 06:10:01.001  202  202 E AndroidRuntime: FATAL EXCEPTION: main\n"
            "12-30 06:10:01.002  202  202 E AndroidRuntime: Process: surf.afk.zan, PID: 202\n",
            encoding="utf-8",
        )
        run_eng(1, "tactile-log-android-multiline-fatal-fail", "check-tactile-log", "android", and_multiline_fatal, "--app-id", "surf.afk.zan")
        empty_log = root / "empty_tactile.log"
        empty_log.write_text("", encoding="utf-8")
        run_eng(1, "tactile-log-empty-fail", "check-tactile-log", "ios", empty_log)
        ios_fatal_log = root / "ios_fatal_error.log"
        ios_fatal_log.write_text("2026-12-30 06:10:01.001 Df Zan[100:1] Fatal error: Unexpectedly found nil\n", encoding="utf-8")
        run_eng(1, "tactile-log-ios-fatal-error-fail", "check-tactile-log", "ios", ios_fatal_log)
        run_eng(0, "tactile-log-clean-pass", "check-tactile-log", "ios", root / "clean.log")
        # write-tactile-summary excludes run.log so inner sha256sums.txt verifies cleanly even as run.log is appended
        tsum_dir = root / "tsum_out"
        tsum_dir.mkdir()
        (tsum_dir / "summary.json").write_text(json.dumps({"git_head": "a" * 40, "git_dirty": False, "artifact_sha256": "b" * 64}), encoding="utf-8")
        (tsum_dir / "run.log").write_text("streaming stdout...\n", encoding="utf-8")
        run_eng(0, "tactile-write-summary-excludes-runlog", "write-tactile-summary", tsum_dir, "ios", "0")
        sums_txt = (tsum_dir / "sha256sums.txt").read_text(encoding="utf-8")
        assert "run.log" not in sums_txt, f"run.log must not appear in inner sha256sums.txt: {sums_txt}"
        chk = subprocess.run(["shasum", "-a", "256", "-c", "sha256sums.txt"], cwd=str(tsum_dir), capture_output=True, text=True)
        assert chk.returncode == 0, f"inner sha256sums.txt verify failed: {chk.stdout} {chk.stderr}"

print("[self-test] PASS shell (extended-smoke-gates): Sync=Off state/log/OCR (rc=20 vs rc=1), iOS privacy snapshot (ASTC4x4/RGBA/BGRA/multi-snap), bottom-line consecutive-row tap, relaunch Page B paint (RGB+RGBA alpha), Android strict allowlist native-crash scoping, Open To = Spaces cold-start, and unified artifact manifest verified")
PYEXT

  # 10. Group 10: capture_android_logcat (guest-tmp + adb pull, fail-closed on shell/pull/0-byte, cleans guest temp)
  local lc_td lc_bin lc_out lc_calls lc_guest
  lc_td="$(mktemp -d "${TMPDIR:-/tmp}/zan-sim-smoke-logcat-test.XXXXXX")"
  lc_bin="$lc_td/bin"
  lc_out="$lc_td/out"
  lc_calls="$lc_td/calls.log"
  lc_guest="$lc_td/guest.log"
  mkdir -p "$lc_bin" "$lc_out"
  ln -s "$(command -v python3)" "$lc_bin/python3"
  ln -s "$(command -v rm)" "$lc_bin/rm"
  ln -s "$(command -v cp)" "$lc_bin/cp"
  cat > "$lc_bin/adb" <<MOCKADB_LC
#!/bin/bash
set -euo pipefail
printf '%s\\n' "\$*" >> "$lc_calls"
if [ "\${1:-}" = "-s" ]; then shift 2; fi
case "\${1:-}" in
  logcat)
    echo "ERROR: bare adb logcat -d must not be called" >&2
    exit 99
    ;;
  shell)
    shift
    case "\$*" in
      *"logcat -d >"*)
        if [ "\${MOCK_LC_MODE:-ok}" = "shell_fail" ]; then
          exit 255
        fi
        if [ "\${MOCK_LC_MODE:-ok}" = "empty" ]; then
          : > "$lc_guest"
        else
          printf 'I/ZanMobile: captured via guest tmp\\n' > "$lc_guest"
        fi
        ;;
      *"rm -f '/data/local/tmp/zan-logcat-"*)
        if [ "\${MOCK_LC_RM_FAIL:-0}" = "once" ] && [ ! -e "$lc_td/rm_once.flag" ]; then
          : > "$lc_td/rm_once.flag"
          exit 1
        fi
        if [ "\${MOCK_LC_RM_FAIL:-0}" = "1" ]; then
          exit 1
        fi
        rm -f "$lc_guest"
        ;;
    esac
    ;;
  pull)
    if [ "\${MOCK_LC_MODE:-ok}" = "pull_fail" ]; then
      exit 1
    fi
    cp "$lc_guest" "\$3"
    ;;
esac
MOCKADB_LC
  chmod +x "$lc_bin/adb"

  # 10a. Happy path: writes guest tmp, pulls non-empty file, removes guest tmp, never calls bare adb logcat
  : > "$lc_calls"
  (
    PATH="$lc_bin"
    export MOCK_LC_MODE="ok"
    capture_android_logcat "emulator-5596" "$lc_out/ok.log" 10
  )
  if [ ! -s "$lc_out/ok.log" ] || [ -e "$lc_guest" ] || \
     ! grep -q "shell logcat -d > '/data/local/tmp/zan-logcat-" "$lc_calls" || \
     ! grep -q " pull /data/local/tmp/zan-logcat-" "$lc_calls" || \
     ! grep -q "shell rm -f '/data/local/tmp/zan-logcat-" "$lc_calls"; then
    rm -rf "$lc_td"
    echo "ERROR: Group 10 happy path failed for capture_android_logcat" >&2
    exit 1
  fi

  # 10b. shell logcat -d returns 255 -> fail-closed with exact rc=255
  local lc_rc=0
  (
    PATH="$lc_bin"
    export MOCK_LC_MODE="shell_fail"
    capture_android_logcat "emulator-5596" "$lc_out/shell_fail.log" 10
  ) 2>/dev/null || lc_rc=$?
  if [ "$lc_rc" -ne 255 ] || [ -e "$lc_out/shell_fail.log" ]; then
    rm -rf "$lc_td"
    echo "ERROR: Group 10 shell_fail must return 255 and leave no output (rc=$lc_rc)" >&2
    exit 1
  fi

  # 10c. adb pull returns non-zero -> fail-closed non-zero & cleans guest tmp
  lc_rc=0
  (
    PATH="$lc_bin"
    export MOCK_LC_MODE="pull_fail"
    capture_android_logcat "emulator-5596" "$lc_out/pull_fail.log" 10
  ) 2>/dev/null || lc_rc=$?
  if [ "$lc_rc" -eq 0 ] || [ -e "$lc_guest" ] || [ -e "$lc_out/pull_fail.log" ]; then
    rm -rf "$lc_td"
    echo "ERROR: Group 10 pull_fail must return non-zero and clean guest tmp (rc=$lc_rc)" >&2
    exit 1
  fi

  # 10d. adb pull produces 0-byte file -> fail-closed non-zero & cleans guest tmp
  lc_rc=0
  (
    PATH="$lc_bin"
    export MOCK_LC_MODE="empty"
    capture_android_logcat "emulator-5596" "$lc_out/empty.log" 10
  ) 2>/dev/null || lc_rc=$?
  if [ "$lc_rc" -eq 0 ] || [ -e "$lc_guest" ] || [ -e "$lc_out/empty.log" ]; then
    rm -rf "$lc_td"
    echo "ERROR: Group 10 0-byte logcat must return non-zero and clean guest tmp (rc=$lc_rc)" >&2
    exit 1
  fi

  # 10e. Case A: directory target & stale file in read-only parent under conditional `if capture_android_logcat`
  mkdir -p "$lc_out/dir_target" "$lc_out/ro_dir"
  printf 'STALE_LOG\n' > "$lc_out/ro_dir/stale.log"
  chmod 555 "$lc_out/ro_dir"
  lc_rc=0
  (
    PATH="$lc_bin"
    export MOCK_LC_MODE="ok"
    if capture_android_logcat "emulator-5596" "$lc_out/dir_target" 10; then
      exit 0
    else
      exit $?
    fi
  ) 2>/dev/null || lc_rc=$?
  if [ "$lc_rc" -ne 1 ]; then
    chmod 755 "$lc_out/ro_dir"
    rm -rf "$lc_td"
    echo "ERROR: Group 10 directory target must fail with rc=1 under conditional call (got rc=$lc_rc)" >&2
    exit 1
  fi
  lc_rc=0
  (
    PATH="$lc_bin"
    export MOCK_LC_MODE="ok"
    if capture_android_logcat "emulator-5596" "$lc_out/ro_dir/stale.log" 10; then
      exit 0
    else
      exit $?
    fi
  ) 2>/dev/null || lc_rc=$?
  chmod 755 "$lc_out/ro_dir"
  if [ "$lc_rc" -ne 1 ]; then
    rm -rf "$lc_td"
    echo "ERROR: Group 10 unremovable stale file must fail with rc=1 under conditional call (got rc=$lc_rc)" >&2
    exit 1
  fi

  # 10f. Case B: observable guest rm outcomes (transient recovery -> clean & 0 WARNING; persistent failure -> WARNING + preserved rc=0/255)
  local lc_err="$lc_td/rm_fail.stderr"
  rm -f "$lc_td/rm_once.flag"
  : > "$lc_calls"
  lc_rc=0
  (
    PATH="$lc_bin"
    export MOCK_LC_MODE="ok"
    export MOCK_LC_RM_FAIL="once"
    capture_android_logcat "emulator-5596" "$lc_out/rm_recover_ok.log" 10
  ) 2>"$lc_err" || lc_rc=$?
  if [ "$lc_rc" -ne 0 ] || [ ! -s "$lc_out/rm_recover_ok.log" ] || [ -e "$lc_guest" ] || grep -Fq "WARNING:" "$lc_err"; then
    rm -rf "$lc_td"
    echo "ERROR: Group 10 transient guest rm failure should recover cleanly with 0 WARNING (rc=$lc_rc err=$(cat "$lc_err"))" >&2
    exit 1
  fi

  : > "$lc_calls"
  lc_rc=0
  (
    PATH="$lc_bin"
    export MOCK_LC_MODE="ok"
    export MOCK_LC_RM_FAIL="1"
    capture_android_logcat "emulator-5596" "$lc_out/rm_warn_ok.log" 10
  ) 2>"$lc_err" || lc_rc=$?
  local rm_guest_path
  rm_guest_path="$(sed -n "s/.*shell rm -f '\([^']*\)'.*/\1/p" "$lc_calls" | head -n 1)"
  if [ "$lc_rc" -ne 0 ] || [ -z "$rm_guest_path" ] || \
     ! grep -Fq "WARNING:" "$lc_err" || ! grep -Fq "emulator-5596" "$lc_err" || ! grep -Fq "$rm_guest_path" "$lc_err"; then
    rm -rf "$lc_td"
    echo "ERROR: Group 10 persistent guest rm-fail (ok capture) check failed (rc=$lc_rc guest=$rm_guest_path err=$(cat "$lc_err"))" >&2
    exit 1
  fi

  : > "$lc_calls"
  lc_rc=0
  (
    PATH="$lc_bin"
    export MOCK_LC_MODE="shell_fail"
    export MOCK_LC_RM_FAIL="1"
    capture_android_logcat "emulator-5596" "$lc_out/rm_warn_fail.log" 10
  ) 2>"$lc_err" || lc_rc=$?
  rm_guest_path="$(sed -n "s/.*shell rm -f '\([^']*\)'.*/\1/p" "$lc_calls" | head -n 1)"
  if [ "$lc_rc" -ne 255 ] || [ -z "$rm_guest_path" ] || \
     ! grep -Fq "WARNING:" "$lc_err" || ! grep -Fq "emulator-5596" "$lc_err" || ! grep -Fq "$rm_guest_path" "$lc_err"; then
    rm -rf "$lc_td"
    echo "ERROR: Group 10 persistent guest rm-fail (shell_fail capture) check failed (rc=$lc_rc guest=$rm_guest_path err=$(cat "$lc_err"))" >&2
    exit 1
  fi
  rm -rf "$lc_td"
  echo "[self-test] PASS shell (capture-android-logcat-pull): guest-tmp+pull happy path, shell-fail(255), pull-fail, 0-byte, dir/stale target, and guest-rm-warning fail-closed verified"
}

run_rounds() {
  local platform="$1" artifact="$2" n rc failed=0
  local codes=()
  validate_out_dir "$OUT_DIR"
  mkdir -p "$OUT_DIR"
  python3 - "$0" "$platform" "$artifact" "$OUT_DIR" "$ROUNDS" <<'PY'
import hashlib, json, subprocess, sys
from pathlib import Path

script, platform, artifact, dest, count = sys.argv[1:]
def git(*args):
    return subprocess.check_output(["git", "-C", Path(script).resolve().parent, *args])

if any(Path(dest).glob("round-*")) or (Path(dest) / "summary.json").exists():
    sys.exit("ERROR: existing smoke results, choose a fresh --out-dir")
head = git("rev-parse", "HEAD").decode().strip()
status = git("status", "--porcelain=v1", "-z", "--no-renames", "-uall")
files = [entry[3:].decode(errors="surrogateescape") for entry in status.split(b"\0") if entry]
digest = hashlib.sha256()
def add_file(path):
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)

bundle = Path(artifact)
if bundle.is_dir():
    # For .app bundles hash sorted relative paths, sizes and file contents.
    for path in sorted(bundle.rglob("*")):
        if path.is_file():
            digest.update(str(path.relative_to(bundle)).encode() + b"\0")
            digest.update(path.stat().st_size.to_bytes(8, "big"))
            add_file(path)
else:
    add_file(bundle)
with (Path(dest) / "summary.json").open("x") as out:
    json.dump(dict(git_head=head, git_dirty=bool(files), git_dirty_files=files,
                   platform=platform, artifact_sha256=digest.hexdigest(),
                   rounds_requested=int(count), rounds_passed=0, rounds=[]), out, indent=2)
PY

  local fn_name="run_${platform}_smoke"
  if [ "$TACTILE_MODE" -eq 1 ]; then
    fn_name="run_${platform}_tactile_smoke"
    warn_if_high_local_load
  fi

  for ((n=1; n<=ROUNDS; n++)); do
    # A conditional invocation would suppress errexit throughout the smoke.
    set +e
    (
      set -e
      OUT_DIR="$OUT_DIR/round-$n"
      mkdir "$OUT_DIR"
      trap cleanup EXIT
      "$fn_name"
    )
    rc=$?
    set -e
    codes+=("$rc")
    if [ "$rc" -ne 0 ]; then failed="$rc"; fi
  done

  if [ "$TACTILE_MODE" -eq 1 ]; then
    run_py_engine summarize-rounds "$OUT_DIR" "$platform" --tactile "${codes[@]}"
    run_py_engine write-tactile-summary "$OUT_DIR" "$platform" "$failed"
  else
    run_py_engine summarize-rounds "$OUT_DIR" "$platform" "${codes[@]}"
  fi
  return "$failed"
}

if [ "$TACTILE_MODE" -eq 1 ] && [ "$MODE" != "android-apk" ] && [ "$MODE" != "ios-sim" ]; then
  echo "ERROR: --tactile requires --ios-sim or --android-apk" >&2
  exit 2
fi

case "$MODE" in
  self-test)
    run_py_engine self-test
    run_shell_self_tests
    ;;
  ab-summary)
    ab_src="$AB_INPUT_PATH"
    ab_tmp_in=""
    if [ "$ab_src" = "-" ]; then
      ab_tmp_in="$(mktemp "${TMPDIR:-/tmp}/zan-ab-stdin.XXXXXX")"
      cat > "$ab_tmp_in"
      ab_src="$ab_tmp_in"
    fi
    ab_args=("ab-summary" "$ab_src" "--format" "$AB_FORMAT")
    if [ -n "$AB_THRESHOLD_MS" ]; then
      ab_args+=("--threshold-ms" "$AB_THRESHOLD_MS")
    fi
    if [ -n "$AB_JSON_OUT" ]; then
      ab_args+=("--json-out" "$AB_JSON_OUT")
    fi
    ab_rc=0
    run_py_engine "${ab_args[@]}" || ab_rc=$?
    if [ -n "$ab_tmp_in" ]; then
      rm -f "$ab_tmp_in"
    fi
    exit "$ab_rc"
    ;;
  coldstart-ab-spec)
    spec_args=("coldstart-ab-spec" "$AB_SPEC_PAIRS")
    if [ -n "$AB_THRESHOLD_MS" ]; then
      spec_args+=("--threshold-ms" "$AB_THRESHOLD_MS")
    fi
    run_py_engine "${spec_args[@]}"
    ;;
  android-apk)
    [ -n "$APK_PATH" ] || { echo "ERROR: --android-apk requires --apk <path>" >&2; exit 2; }
    [ -n "$OUT_DIR" ] || { echo "ERROR: --android-apk requires --out-dir <dir>" >&2; exit 2; }
    run_rounds android "$APK_PATH"
    ;;
  ios-sim)
    [ -n "$APP_PATH" ] || { echo "ERROR: --ios-sim requires --app <path>" >&2; exit 2; }
    [ -n "$OUT_DIR" ] || { echo "ERROR: --ios-sim requires --out-dir <dir>" >&2; exit 2; }
    run_rounds ios "$APP_PATH"
    ;;
  *)
    usage >&2
    exit 2
    ;;
esac
