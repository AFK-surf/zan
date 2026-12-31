#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -eq 0 ]; then
  echo "usage: $0 <pkg> [pkg...]" >&2
  exit 2
fi

update_timeout="${APT_UPDATE_TIMEOUT:-150}"
install_timeout="${APT_INSTALL_TIMEOUT:-120}"
deadline_epoch="${APT_DEADLINE_EPOCH:-}"
if ! [[ "$update_timeout" =~ ^[1-9][0-9]{0,3}$ ]] || [ "$update_timeout" -gt 3600 ] \
  || ! [[ "$install_timeout" =~ ^[1-9][0-9]{0,3}$ ]] || [ "$install_timeout" -gt 3600 ]; then
  echo "[apt-install] invalid timeout (expected 1..3600): APT_UPDATE_TIMEOUT=$update_timeout APT_INSTALL_TIMEOUT=$install_timeout" >&2
  exit 2
fi
if [ -n "$deadline_epoch" ] && ! [[ "$deadline_epoch" =~ ^[1-9][0-9]{8,10}$ ]]; then
  echo "[apt-install] invalid APT_DEADLINE_EPOCH: $deadline_epoch" >&2
  exit 2
fi

all_installed=1
for pkg in "$@"; do
  if ! dpkg -s "$pkg" 2>/dev/null | grep -qx 'Status: install ok installed'; then
    all_installed=0
    break
  fi
done
if [ "$all_installed" -eq 1 ]; then
  printf '[apt-install] %s already installed: %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$*"
  exit 0
fi

pgid_file="$(mktemp)"
child_pid=""
cleanup_pgid() {
  rm -f -- "$pgid_file"
}
group_alive() {
  local pgid="$1"
  sudo kill -0 -- "-$pgid" 2>/dev/null || kill -0 -- "-$pgid" 2>/dev/null
}
pid_alive() {
  local pid="$1"
  sudo kill -0 "$pid" 2>/dev/null || kill -0 "$pid" 2>/dev/null
}
stop_child() {
  local pid="$child_pid"
  local target_pgid=""
  if [ -f "$pgid_file" ]; then
    target_pgid="$(tr -d '[:space:]' < "$pgid_file" 2>/dev/null || true)"
  fi
  if [[ "$target_pgid" =~ ^[1-9][0-9]{0,9}$ ]] && [ "$target_pgid" -gt 1 ] && [ "$target_pgid" != "$$" ]; then
    sudo kill -TERM -- "-$target_pgid" 2>/dev/null || kill -TERM -- "-$target_pgid" 2>/dev/null || true
    local w=0
    while [ "$w" -lt 30 ]; do
      if ! group_alive "$target_pgid" && { [ -z "$pid" ] || ! pid_alive "$pid"; }; then
        break
      fi
      sleep 0.1
      w=$((w + 1))
    done
    if group_alive "$target_pgid" || { [ -n "$pid" ] && pid_alive "$pid"; }; then
      sudo kill -KILL -- "-$target_pgid" 2>/dev/null || kill -KILL -- "-$target_pgid" 2>/dev/null || true
      if [ -n "$pid" ]; then
        sudo kill -KILL "$pid" 2>/dev/null || kill -KILL "$pid" 2>/dev/null || true
      fi
      local k=0
      while [ "$k" -lt 20 ]; do
        if ! group_alive "$target_pgid" && { [ -z "$pid" ] || ! pid_alive "$pid"; }; then
          break
        fi
        sleep 0.1
        k=$((k + 1))
      done
    fi
  elif [ -n "$pid" ] && pid_alive "$pid"; then
    sudo kill -TERM "$pid" 2>/dev/null || kill -TERM "$pid" 2>/dev/null || true
    local w=0
    while [ "$w" -lt 30 ] && pid_alive "$pid"; do
      sleep 0.1
      w=$((w + 1))
    done
    if pid_alive "$pid"; then
      sudo kill -KILL "$pid" 2>/dev/null || kill -KILL "$pid" 2>/dev/null || true
      local k=0
      while [ "$k" -lt 20 ] && pid_alive "$pid"; do
        sleep 0.1
        k=$((k + 1))
      done
    fi
  fi
  [ -z "$pid" ] || wait "$pid" 2>/dev/null || true
  child_pid=""
  cleanup_pgid
}
on_signal() {
  local sig="$1"
  printf '[apt-install] %s received SIG%s, stopping child\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$sig" >&2
  stop_child
  if [ "$sig" = "INT" ]; then
    exit 130
  fi
  exit 143
}
trap cleanup_pgid EXIT
trap 'on_signal TERM' TERM
trap 'on_signal INT' INT

remaining_budget() {
  if [ -z "$deadline_epoch" ]; then
    echo ""
    return 0
  fi
  local now
  now="$(date +%s)"
  echo $((deadline_epoch - now))
}

clamp_timeout() {
  local base="$1"
  local rem
  rem="$(remaining_budget)"
  if [ -z "$rem" ]; then
    echo "$base"
    return 0
  fi
  if [ "$rem" -le 5 ]; then
    return 1
  fi
  if [ "$rem" -lt "$base" ]; then
    echo "$rem"
  else
    echo "$base"
  fi
}

apt_opts=(
  -o Acquire::http::Timeout=15
  -o Acquire::https::Timeout=15
  -o Acquire::Retries=2
  -o Acquire::Languages=none
  -o Acquire::GzipIndexes=true
  -o DPkg::Lock::Timeout=30
)

run_apt_cmd() {
  local step_timeout="$1"
  shift
  : > "$pgid_file"
  sudo setsid --wait bash -c 'set -euo pipefail; printf "%s\n" "$$" > "$1"; shift; exec timeout -k 5 "$@"' _ \
    "$pgid_file" "$step_timeout" env DEBIAN_FRONTEND=noninteractive apt-get "${apt_opts[@]}" "$@" &
  child_pid=$!
  local rc=0
  wait "$child_pid" || rc=$?
  child_pid=""
  : > "$pgid_file"
  return "$rc"
}

update_done=0
for attempt in 1 2 3; do
  printf '[apt-install] %s attempt %d/3: %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$attempt" "$*"

  need_update=1
  if [ -n "$deadline_epoch" ] && [ "$update_done" -eq 1 ]; then
    if [ "$attempt" -eq 2 ]; then
      need_update=0
    else
      rem="$(remaining_budget)"
      if [ "$rem" -le $((update_timeout + 15)) ]; then
        need_update=0
      fi
    fi
  fi

  update_ok=1
  if [ "$need_update" -eq 1 ]; then
    if ! step_update_timeout="$(clamp_timeout "$update_timeout")"; then
      printf '[apt-install] %s deadline budget exhausted before update (deadline=%s)\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$deadline_epoch" >&2
      exit 124
    fi
    if run_apt_cmd "$step_update_timeout" update; then
      update_done=1
    else
      update_ok=0
    fi
  else
    printf '[apt-install] %s attempt %d/3: skipping apt-get update (already succeeded)\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$attempt"
  fi

  if [ "$update_ok" -eq 1 ]; then
    if ! step_install_timeout="$(clamp_timeout "$install_timeout")"; then
      printf '[apt-install] %s deadline budget exhausted before install (deadline=%s)\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$deadline_epoch" >&2
      exit 124
    fi
    if run_apt_cmd "$step_install_timeout" install -y --no-install-recommends "$@"; then
      exit 0
    fi
  fi

  if [ "$attempt" -lt 3 ]; then
    rem="$(remaining_budget)"
    if [ -n "$rem" ] && [ "$rem" -le 8 ]; then
      printf '[apt-install] %s deadline budget exhausted before retry backoff (rem=%ss, deadline=%s)\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$rem" "$deadline_epoch" >&2
      exit 124
    fi
    sleep 3 &
    child_pid=$!
    wait "$child_pid" || true
    child_pid=""
  fi
done

echo "[apt-install] failed after 3 attempts: $*" >&2
exit 1
