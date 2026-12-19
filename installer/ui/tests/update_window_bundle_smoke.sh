#!/usr/bin/env bash
# The update window as it ships on macOS, inside Zan.app/Contents/MacOS, where a closed window is only put away: it
# must still end as its stdin pipe ends (at once after DONE, after the failure's linger after ERROR, at once with no
# input at all), the way zan-updater relaunch drives it.
#   bash installer/ui/tests/update_window_bundle_smoke.sh <zan-setup-ui>
set -euo pipefail
ui="$1"
work="$(mktemp -d "${TMPDIR:-/tmp}/zan-update-window.XXXXXX")"
trap 'wait 2>/dev/null || true; rm -rf "$work"' EXIT

now_ms() { perl -MTime::HiRes=time -e 'printf "%d\n", time() * 1000'; }

# run <case> <max ms after the pipe ends> <min ms> <lines...>
run() {
  local name="$1" max="$2" min="$3"
  shift 3
  local app="$work/$name/Zan.app"
  mkdir -p "$app/Contents/MacOS"
  cat > "$app/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>surf.afk.zan.update-window-smoke</string>
<key>CFBundleExecutable</key><string>Zan</string>
<key>CFBundlePackageType</key><string>APPL</string>
</dict></plist>
PLIST
  cp "$ui" "$app/Contents/MacOS/zan-setup-ui"
  local exe="$app/Contents/MacOS/zan-setup-ui"
  local fifo="$work/$name.in"
  mkfifo "$fifo"
  ZAN_UPDATE_UI=1 ZAN_UPDATE_VERSION=0.5.8 "$exe" < "$fifo" > "$work/$name.log" 2>&1 &
  local pid=$!
  exec 3> "$fifo"
  local line
  for line in "$@"; do printf '%s\n' "$line" >&3; sleep 0.5; done
  local ended
  ended="$(now_ms)"
  exec 3>&-
  while kill -0 "$pid" 2>/dev/null; do
    if [ $(( $(now_ms) - ended )) -gt "$max" ]; then
      kill -9 "$pid" 2>/dev/null || true
      echo "FAIL: $name: still running ${max} ms after its pipe ended" >&2
      cat "$work/$name.log" >&2
      exit 1
    fi
    sleep 0.05
  done
  local rc=0
  wait "$pid" || rc=$?
  local took=$(( $(now_ms) - ended ))
  if [ "$rc" -ne 0 ]; then echo "FAIL: $name: exit $rc" >&2; cat "$work/$name.log" >&2; exit 1; fi
  if [ "$took" -lt "$min" ]; then echo "FAIL: $name: gone after $took ms, before the failure could be read" >&2; exit 1; fi
  echo "update window in Zan.app gone ${took} ms after its pipe ended ($name)"
}

tab=$'\t'
(rc=0; run done 3000 0 "PROGRESS${tab}-1${tab}Installing update${tab}" "PROGRESS${tab}100${tab}Starting Zan${tab}" "DONE${tab}/Applications/Zan.app" >"$work/done.out" 2>"$work/done.err" || rc=$?; echo "$rc" >"$work/done.rc") &
pid_done=$!
(rc=0; run error 12000 7000 "PROGRESS${tab}-1${tab}Installing update${tab}" "ERROR${tab}Another Zan window is still open. Zan reopens on the version you had." >"$work/error.out" 2>"$work/error.err" || rc=$?; echo "$rc" >"$work/error.rc") &
pid_error=$!
(rc=0; run empty 3000 0 >"$work/empty.out" 2>"$work/empty.err" || rc=$?; echo "$rc" >"$work/empty.rc") &
pid_empty=$!

wait "$pid_done" "$pid_error" "$pid_empty" || true
failed=0
for name in done error empty; do
  [ -s "$work/$name.out" ] && cat "$work/$name.out"
  [ -s "$work/$name.err" ] && cat "$work/$name.err" >&2
  rc="$(cat "$work/$name.rc" 2>/dev/null || echo 1)"
  if [ "$rc" != 0 ]; then failed=1; fi
done
if [ "$failed" != 0 ]; then exit 1; fi
echo "UPDATE_WINDOW_BUNDLE_SMOKE_OK"
