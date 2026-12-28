#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
build_only_dir=""
if [[ "${1:-}" == --build-only ]]; then
  build_only_dir="${2:?usage: remote_test.sh --build-only <dir>}"
  mkdir -p "$build_only_dir"
  build_only_dir="$(cd "$build_only_dir" && pwd)"
fi
tmp=$(mktemp -d)
trap 'wait 2>/dev/null || true; rm -rf "$tmp"' EXIT
export LC_ALL=C

build_harnesses() {
  local out_dir="$1"
  local host=ui/deps/invar/packages/host
  local cas_cc="ui/scripts/cpp_host_harness.py"
  local flags=(-fobjc-arc -Wall -Werror -Iengine/overlay -Iengine/overlay/chrome/browser/ui/zan)

  # All 7 harnesses are independent at compile time (dlopen $lib at run time). Cache .o compiles only and keep links uncached.
  local cc_pids=() cc_rc=0 cc_pid
  python3 -B "$cas_cc" --cas-compile -o "$tmp/host.o" -- \
    clang "${flags[@]}" -I"$host/remote" -c ui/scripts/remote_host_test.m -o "$tmp/host.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/wire.o" -- \
    clang "${flags[@]}" -I"$host/remote" -c "$host/wire/iv_wire.c" -o "$tmp/wire.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/invoke.o" -- \
    clang "${flags[@]}" -I"$host/native" -Iui/deps/invar/packages/host_remote/native -c ui/scripts/remote_invoke_test.m -o "$tmp/invoke.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/card.o" -- \
    clang "${flags[@]}" -I"$host/native" -Iui/deps/invar/packages/host_remote/native -c ui/scripts/remote_card_test.m -o "$tmp/card.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/reentry.o" -- \
    clang "${flags[@]}" -c ui/scripts/remote_reentry_test.m -o "$tmp/reentry.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/bar.o" -- \
    clang "${flags[@]}" -c ui/scripts/remote_little_zan_test.m -o "$tmp/bar.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/present.o" -- \
    clang++ -std=c++20 "${flags[@]}" -c ui/scripts/little_zan_present_test.mm -o "$tmp/present.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/hidden_drag.o" -- \
    clang++ -std=c++20 "${flags[@]}" -c ui/scripts/mac_hidden_pointer_drag_test.mm -o "$tmp/hidden_drag.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/gpu.o" -- \
    clang "${flags[@]}" -c ui/scripts/remote_gpu_test.m -o "$tmp/gpu.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/abi_up.o" -- \
    cc -std=c11 -Wall -Wextra -Werror -pedantic -DABI_UPSTREAM -I"$host/native" \
    -c ui/scripts/webview_abi_parity_test.c -o "$tmp/abi_up.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/abi_mir.o" -- \
    cc -std=c11 -Wall -Wextra -Werror -pedantic -DABI_MIRROR -Iengine/overlay -Iengine/overlay/chrome/browser/ui/zan \
    -c ui/scripts/webview_abi_parity_test.c -o "$tmp/abi_mir.o" &
  cc_pids+=("$!")
  python3 -B "$cas_cc" --cas-compile -o "$tmp/abi_drv.o" -- \
    cc -std=c11 -Wall -Wextra -Werror -pedantic -DABI_DRIVER \
    -c ui/scripts/webview_abi_parity_test.c -o "$tmp/abi_drv.o" &
  cc_pids+=("$!")
  for cc_pid in "${cc_pids[@]}"; do
    wait "$cc_pid" || cc_rc=$?
  done
  test "$cc_rc" = 0

  local ld_pids=() ld_rc=0 ld_pid
  clang -fobjc-arc "$tmp/host.o" "$tmp/wire.o" \
    -framework AppKit -framework Foundation -framework QuartzCore -o "$out_dir/host" &
  ld_pids+=("$!")
  clang -fobjc-arc "$tmp/invoke.o" -Wl,-dead_strip -framework AppKit -framework Foundation -o "$out_dir/invoke" &
  ld_pids+=("$!")
  clang -fobjc-arc "$tmp/card.o" -Wl,-dead_strip -framework AppKit -framework Foundation -o "$out_dir/card" &
  ld_pids+=("$!")
  clang -fobjc-arc "$tmp/reentry.o" -framework AppKit -framework Foundation -o "$out_dir/reentry" &
  ld_pids+=("$!")
  clang -fobjc-arc "$tmp/bar.o" -framework AppKit -framework Foundation -o "$out_dir/bar" &
  ld_pids+=("$!")
  clang++ -std=c++20 -fobjc-arc "$tmp/present.o" \
    -framework AppKit -framework Foundation -framework QuartzCore -o "$out_dir/present" &
  ld_pids+=("$!")
  clang++ -std=c++20 -fobjc-arc "$tmp/hidden_drag.o" \
    -framework Cocoa -o "$out_dir/hidden_drag" &
  ld_pids+=("$!")
  clang -fobjc-arc "$tmp/gpu.o" -framework Foundation -framework Metal -o "$out_dir/gpu" &
  ld_pids+=("$!")
  cc "$tmp/abi_up.o" "$tmp/abi_mir.o" "$tmp/abi_drv.o" -o "$out_dir/abi_parity" &
  ld_pids+=("$!")
  for ld_pid in "${ld_pids[@]}"; do
    wait "$ld_pid" || ld_rc=$?
  done
  test "$ld_rc" = 0
}

if [[ -n "$build_only_dir" ]]; then
  build_harnesses "$build_only_dir"
  exit 0
fi

lib="$PWD/ui/out/libzan_remote.dylib"
# Run the 6 read-only nm/otool/strings dumps in parallel; fail closed if any exits non-zero.
dump_pids=()
nm "$lib" >"$tmp/names" &
dump_pids+=("$!")
otool -L "$lib" >"$tmp/links" &
dump_pids+=("$!")
otool -l "$lib" >"$tmp/sections" &
dump_pids+=("$!")
otool -v -s __TEXT __objc_methname "$lib" >"$tmp/objc" &
dump_pids+=("$!")
otool -v -s __TEXT __objc_classname "$lib" >"$tmp/objc_cls" &
dump_pids+=("$!")
strings -a "$lib" >"$tmp/strings" &
dump_pids+=("$!")
dump_rc=0
for dump_pid in "${dump_pids[@]}"; do
  wait "$dump_pid" || dump_rc=$?
done
test "$dump_rc" = 0
grep -q 'hitTest:' "$tmp/objc"
grep -q 'hitTest:' "$tmp/strings"
grep -q '_iv_host_encode' "$tmp/names"
grep -q AppKit.framework "$tmp/links"
grep -q __text "$tmp/sections"
if grep -E 'MTL[0-9]?[A-Z]|CAMetalLayer|Metal(Kit)?\.framework|newCommandQueue|commandBuffer|newTextureWith|newBufferWithLength:options:|presentDrawable:|(render|compute|blit)CommandEncoder|_iv_gpu_' \
    "$tmp"/{names,links,sections,objc,objc_cls}; then
  exit 1
else
  [[ $? == 1 ]] || exit 1
fi
# Raw strings require a lowercase letter plus a following letter after MTL[0-9]?[A-Z]+ (matching real Apple SDK
# Metal 3/4, acronym, and short-word identifiers like MTLDevice, MTLIOCreateCompressionContext, MTL4CommandQueue,
# and __MTLIsInternalBuild, while avoiding packed icon path false positives like `nMTLTDTo.pN` and `MnMTLT:Tn`).
if grep -E 'MTL[0-9]?[A-Z]+[a-z][A-Za-z]|CAMetalLayer|Metal(Kit)?\.framework|newCommandQueue|commandBuffer|newTextureWith|newBufferWithLength:options:|presentDrawable:|(render|compute|blit)CommandEncoder|_iv_gpu_' \
    "$tmp/strings"; then
  exit 1
else
  [[ $? == 1 ]] || exit 1
fi
echo "Remote: no Metal imports or selectors"

if [[ -n "${ZAN_REMOTE_HARNESS_DIR:-}" ]]; then
  for bin in host invoke card reentry bar present hidden_drag gpu abi_parity; do
    test -x "$ZAN_REMOTE_HARNESS_DIR/$bin" || {
      echo "ERROR: missing prebuilt remote test harness: $ZAN_REMOTE_HARNESS_DIR/$bin" >&2
      exit 1
    }
    cp -p "$ZAN_REMOTE_HARNESS_DIR/$bin" "$tmp/$bin"
  done
else
  build_harnesses "$tmp"
fi

# Run standalone non-$lib/non-Metal unit harnesses concurrently beside the first $lib host test,
# then print their outputs in original order before the Metal/GPU replay phase.
# little_zan_present_test asserts global WindowServer key-window focus and cross-process Z-order,
# so never run it concurrently with other AppKit window harnesses (and let verify-native-ui.sh defer
# it until all background AppKit tests have drained).
"$tmp/abi_parity"
"$tmp/hidden_drag"
"$tmp/invoke" >"$tmp/invoke.out" 2>&1 &
run_invoke=$!
"$tmp/card" >"$tmp/card.out" 2>&1 &
run_card=$!

"$tmp/host" "$lib" "--user-data-dir=$tmp"
invoke_rc=0
wait "$run_invoke" || invoke_rc=$?
cat "$tmp/invoke.out"
test "$invoke_rc" == 0
card_rc=0
wait "$run_card" || card_rc=$?
cat "$tmp/card.out"
test "$card_rc" == 0
"$tmp/reentry" "$lib"
"$tmp/bar" "$lib" bar
"$tmp/bar" "$lib" toolbar
if [ -n "${ZAN_REMOTE_DEFER_PRESENT:-}" ]; then
  cp "$tmp/present" "$ZAN_REMOTE_DEFER_PRESENT"
else
  "$tmp/present"
fi
rc=0
"$tmp/gpu" || rc=$?
if [[ $rc == 77 && ${GITHUB_ACTIONS:-} == true ]]; then
  echo 'No Metal device, skipped remote GPU replay'
  if [ -n "${ZAN_REMOTE_DEFER_GPU_DIR:-}" ]; then
    mkdir -p "$ZAN_REMOTE_DEFER_GPU_DIR"
    rm -f "$ZAN_REMOTE_DEFER_GPU_DIR/host" "$ZAN_REMOTE_DEFER_GPU_DIR/gpu"
    : >"$ZAN_REMOTE_DEFER_GPU_DIR/skipped"
  fi
  exit 0
fi
test "$rc" == 0
if [ -n "${ZAN_REMOTE_DEFER_GPU_DIR:-}" ]; then
  mkdir -p "$ZAN_REMOTE_DEFER_GPU_DIR"
  rm -f "$ZAN_REMOTE_DEFER_GPU_DIR/skipped"
  cp "$tmp/host" "$ZAN_REMOTE_DEFER_GPU_DIR/host"
  cp "$tmp/gpu" "$ZAN_REMOTE_DEFER_GPU_DIR/gpu"
  chmod +x "$ZAN_REMOTE_DEFER_GPU_DIR/host" "$ZAN_REMOTE_DEFER_GPU_DIR/gpu"
else
  "$tmp/host" "$lib" "$tmp/gpu" "$PWD/ui/out/libzan_invar_gpu.dylib"
fi
