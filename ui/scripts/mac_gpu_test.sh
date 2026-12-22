#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp="$(mktemp -d)"
trap 'wait 2>/dev/null || true; rm -rf "$tmp"' EXIT
wire=ui/deps/invar/packages/host/wire
cas_cc="ui/scripts/cpp_host_harness.py"
# Cache object compiles only; keep the framework link uncached.
python3 -B "$cas_cc" --cas-compile -o "$tmp/wire.o" -- \
  clang -c "$wire/iv_wire.c" -o "$tmp/wire.o" &
cc_wire=$!
python3 -B "$cas_cc" --cas-compile -o "$tmp/probe.o" -- \
  clang++ -std=c++20 -fobjc-arc -Wall -Werror -Iengine/overlay -I"$wire" \
  -c ui/scripts/mac_gpu_test.mm -o "$tmp/probe.o" &
cc_probe=$!
cc_rc=0
wait "$cc_wire" || cc_rc=$?
wait "$cc_probe" || cc_rc=$?
test "$cc_rc" = 0
clang++ -std=c++20 -fobjc-arc "$tmp/probe.o" "$tmp/wire.o" -framework Foundation -framework IOSurface \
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
