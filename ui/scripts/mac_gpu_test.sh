#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
wire=ui/deps/invar/packages/host/wire
clang -c "$wire/iv_wire.c" -o "$tmp/wire.o"
clang++ -std=c++20 -fobjc-arc -Wall -Werror -Iengine/overlay -I"$wire" \
  ui/scripts/mac_gpu_test.mm "$tmp/wire.o" -framework Foundation -framework IOSurface \
  -framework Metal -o "$tmp/probe"
if [ -n "${ZAN_MAC_GPU_DEFER_PROBE:-}" ]; then
  cp "$tmp/probe" "$ZAN_MAC_GPU_DEFER_PROBE"
  chmod +x "$ZAN_MAC_GPU_DEFER_PROBE"
  exit 0
fi
rc=0
"$tmp/probe" "$1" || rc=$?
if [[ $rc == 77 && ${GITHUB_ACTIONS:-} == true ]]; then exit 0; fi
exit "$rc"
