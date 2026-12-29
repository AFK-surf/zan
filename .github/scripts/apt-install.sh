#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -eq 0 ]; then
  echo "usage: $0 <pkg> [pkg...]" >&2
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

apt_opts=(
  -o Acquire::http::Timeout=15
  -o Acquire::https::Timeout=15
  -o Acquire::Retries=2
  -o Acquire::Languages=none
  -o Acquire::GzipIndexes=true
  -o DPkg::Lock::Timeout=30
)
for attempt in 1 2 3; do
  printf '[apt-install] %s attempt %d/3: %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$attempt" "$*"
  if sudo timeout --foreground -k 5 150 env DEBIAN_FRONTEND=noninteractive apt-get "${apt_opts[@]}" update \
    && sudo timeout --foreground -k 5 120 env DEBIAN_FRONTEND=noninteractive apt-get "${apt_opts[@]}" install -y --no-install-recommends "$@"; then
    exit 0
  fi
  if [ "$attempt" -lt 3 ]; then
    sleep 3
  fi
done

echo "[apt-install] failed after 3 attempts: $*" >&2
exit 1
