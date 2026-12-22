#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'wait 2>/dev/null || true; rm -rf "$tmp"' EXIT
export LC_ALL=C
lib="$PWD/ui/out/libzan_remote.dylib"
nm "$lib" >"$tmp/names"
nm ui/out/libzan_invar_shell.dylib >"$tmp/local"
otool -L "$lib" >"$tmp/links"
otool -l "$lib" >"$tmp/sections"
otool -v -s __TEXT __objc_methname "$lib" >"$tmp/objc"
strings -a "$lib" >"$tmp/strings"
grep -q 'hitTest:' "$tmp/objc"
grep -q 'hitTest:' "$tmp/strings"
grep -q '_iv_host_encode' "$tmp/names"
grep -q AppKit.framework "$tmp/links"
grep -q __text "$tmp/sections"
if grep -E 'MTL[A-Z]|CAMetalLayer|Metal(Kit)?\.framework|newCommandQueue|commandBuffer|newTextureWith|newBufferWithLength:options:|presentDrawable:|(render|compute|blit)CommandEncoder|_iv_gpu_' \
    "$tmp"/{names,links,sections,objc,strings}; then
  exit 1
else
  [[ $? == 1 ]] || exit 1
fi
# The runtime seeds its hash table on load. No graphics initializers.
for f in local names; do
  awk '/_OBJC_CLASS_\$_/ && NF == 3 {print $3}' "$tmp/$f" | sort -u >"$tmp/$f.classes"
  test -s "$tmp/$f.classes"
done
comm -12 "$tmp/names.classes" "$tmp/local.classes" >"$tmp/conflicts"
test ! -s "$tmp/conflicts" || { cat "$tmp/conflicts"; exit 1; }
echo "Remote: no Metal imports, selectors or duplicate Objective-C classes"
host=ui/deps/invar/packages/host
cas_cc="ui/scripts/cpp_host_harness.py"
flags=(-fobjc-arc -Wall -Werror -Iengine/overlay -Iengine/overlay/chrome/browser/ui/zan)

# All 7 harnesses are independent at compile time (dlopen $lib at run time). Cache .o compiles only and keep links uncached.
cc_pids=()
python3 -B "$cas_cc" --cas-compile -o "$tmp/host.o" -- \
  clang "${flags[@]}" -I"$host/remote" -c ui/scripts/remote_host_test.m -o "$tmp/host.o" &
cc_pids+=("$!")
python3 -B "$cas_cc" --cas-compile -o "$tmp/wire.o" -- \
  clang "${flags[@]}" -I"$host/remote" -c "$host/wire/iv_wire.c" -o "$tmp/wire.o" &
cc_pids+=("$!")
python3 -B "$cas_cc" --cas-compile -o "$tmp/invoke.o" -- \
  clang "${flags[@]}" -Iui/deps/invar/packages/host_remote/native -c ui/scripts/remote_invoke_test.m -o "$tmp/invoke.o" &
cc_pids+=("$!")
python3 -B "$cas_cc" --cas-compile -o "$tmp/card.o" -- \
  clang "${flags[@]}" -Iui/deps/invar/packages/host_remote/native -c ui/scripts/remote_card_test.m -o "$tmp/card.o" &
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
python3 -B "$cas_cc" --cas-compile -o "$tmp/gpu.o" -- \
  clang "${flags[@]}" -c ui/scripts/remote_gpu_test.m -o "$tmp/gpu.o" &
cc_pids+=("$!")
cc_rc=0
for cc_pid in "${cc_pids[@]}"; do
  wait "$cc_pid" || cc_rc=$?
done
test "$cc_rc" = 0

ld_pids=()
clang -fobjc-arc "$tmp/host.o" "$tmp/wire.o" \
  -framework AppKit -framework Foundation -framework QuartzCore -o "$tmp/host" &
ld_pids+=("$!")
clang -fobjc-arc "$tmp/invoke.o" -Wl,-dead_strip -framework AppKit -framework Foundation -o "$tmp/invoke" &
ld_pids+=("$!")
clang -fobjc-arc "$tmp/card.o" -Wl,-dead_strip -framework AppKit -framework Foundation -o "$tmp/card" &
ld_pids+=("$!")
clang -fobjc-arc "$tmp/reentry.o" -framework AppKit -framework Foundation -o "$tmp/reentry" &
ld_pids+=("$!")
clang -fobjc-arc "$tmp/bar.o" -framework AppKit -framework Foundation -o "$tmp/bar" &
ld_pids+=("$!")
clang++ -std=c++20 -fobjc-arc "$tmp/present.o" \
  -framework AppKit -framework Foundation -framework QuartzCore -o "$tmp/present" &
ld_pids+=("$!")
clang -fobjc-arc "$tmp/gpu.o" -framework Foundation -framework Metal -o "$tmp/gpu" &
ld_pids+=("$!")
ld_rc=0
for ld_pid in "${ld_pids[@]}"; do
  wait "$ld_pid" || ld_rc=$?
done
test "$ld_rc" = 0

# Run standalone non-$lib/non-Metal unit harnesses concurrently beside the first $lib host test,
# then print their outputs in original order before the Metal/GPU replay phase.
# little_zan_present_test asserts global WindowServer key-window focus and cross-process Z-order,
# so never run it concurrently with other AppKit window harnesses (and let verify-native-ui.sh defer
# it until all background AppKit tests have drained).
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
"$tmp/bar" "$lib" sidebar
if [ -n "${ZAN_REMOTE_DEFER_GPU_DIR:-}" ]; then
  mkdir -p "$ZAN_REMOTE_DEFER_GPU_DIR"
  rm -f "$ZAN_REMOTE_DEFER_GPU_DIR/skipped"
  cp "$tmp/host" "$ZAN_REMOTE_DEFER_GPU_DIR/host"
  cp "$tmp/gpu" "$ZAN_REMOTE_DEFER_GPU_DIR/gpu"
  chmod +x "$ZAN_REMOTE_DEFER_GPU_DIR/host" "$ZAN_REMOTE_DEFER_GPU_DIR/gpu"
else
  "$tmp/host" "$lib" "$tmp/gpu" "$PWD/ui/out/libzan_invar_gpu.dylib"
fi
