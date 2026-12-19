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
flags=(-fobjc-arc -Wall -Werror -Iengine/overlay -Iengine/overlay/chrome/browser/ui/zan)

# All 7 harnesses are independent at compile time (dlopen $lib at run time), so compile them concurrently.
clang "${flags[@]}" -I"$host/remote" ui/scripts/remote_host_test.m "$host/wire/iv_wire.c" \
  -framework AppKit -framework Foundation -framework QuartzCore -o "$tmp/host" &
cc_host=$!
clang "${flags[@]}" -Iui/deps/invar/packages/host_remote/native ui/scripts/remote_invoke_test.m \
  -Wl,-dead_strip -framework AppKit -framework Foundation -o "$tmp/invoke" &
cc_invoke=$!
clang "${flags[@]}" -Iui/deps/invar/packages/host_remote/native ui/scripts/remote_card_test.m \
  -Wl,-dead_strip -framework AppKit -framework Foundation -o "$tmp/card" &
cc_card=$!
clang "${flags[@]}" ui/scripts/remote_reentry_test.m -framework AppKit -framework Foundation -o "$tmp/reentry" &
cc_reentry=$!
clang "${flags[@]}" ui/scripts/remote_little_zan_test.m -framework AppKit -framework Foundation -o "$tmp/bar" &
cc_bar=$!
clang++ -std=c++20 "${flags[@]}" ui/scripts/little_zan_present_test.mm \
  -framework AppKit -framework Foundation -framework QuartzCore -o "$tmp/present" &
cc_present=$!
clang "${flags[@]}" ui/scripts/remote_gpu_test.m -framework Foundation -framework Metal -o "$tmp/gpu" &
cc_gpu=$!

for cc_pid in "$cc_host" "$cc_invoke" "$cc_card" "$cc_reentry" "$cc_bar" "$cc_present" "$cc_gpu"; do
  wait "$cc_pid"
done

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
  exit 0
fi
test "$rc" == 0
"$tmp/bar" "$lib" sidebar
"$tmp/host" "$lib" "$tmp/gpu" "$PWD/ui/out/libzan_invar_gpu.dylib"
