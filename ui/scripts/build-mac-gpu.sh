#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
host=ui/deps/invar/packages/host
out="${1:-ui/out/libzan_invar_gpu.dylib}"
mkdir -p "$(dirname "$out")"
# The 3D passes run on pion-native's gpu, resolved from the authorized zan_shell root and checked against Invar's pion.lock.
gpu=$(PIONC="${PIONC:-}" python3 -B ui/scripts/build-win-gpu.py --resolve-gpu-native-dir)
objdir=$(mktemp -d)
trap 'wait 2>/dev/null || true; rm -rf "$objdir"' EXIT
cas_cc="ui/scripts/cpp_host_harness.py"
cflags=(-arch arm64 -O2 -gline-tables-only -fdebug-compilation-dir=. "-fdebug-prefix-map=$PWD=." -Wall -Werror -mmacosx-version-min=12.0 \
  -Iengine/overlay/gpu/ipc/service/zan -I"$host/remote" -I"$host/native" -I"$host/compat" -I"$gpu")
# Cache object compiles only (keep the dylib link uncached so link inputs are never masked).
cc_pids=()
python3 -B "$cas_cc" --cas-compile --work "$gpu" -o "$objdir/zan_gpu.o" -- \
  clang "${cflags[@]}" -fobjc-arc -c ui/native/zan_gpu.c -o "$objdir/zan_gpu.o" &
cc_pids+=("$!")
python3 -B "$cas_cc" --cas-compile --work "$gpu" -o "$objdir/iv_wire.o" -- \
  clang "${cflags[@]}" -c "$host/wire/iv_wire.c" -o "$objdir/iv_wire.o" &
cc_pids+=("$!")
python3 -B "$cas_cc" --cas-compile --work "$gpu" -o "$objdir/iv_metal.o" -- \
  clang "${cflags[@]}" -fobjc-arc -c "$host/remote/iv_metal.m" -o "$objdir/iv_metal.o" &
cc_pids+=("$!")
python3 -B "$cas_cc" --cas-compile --work "$gpu" -o "$objdir/pion_gpu.o" -- \
  clang -arch arm64 -std=c11 -O2 -mmacosx-version-min=12.0 -I"$gpu" -c "$gpu/pion_gpu.c" -o "$objdir/pion_gpu.o" &
cc_pids+=("$!")
python3 -B "$cas_cc" --cas-compile --work "$gpu" -o "$objdir/pion_gpu_metal.o" -- \
  clang -arch arm64 -O2 -fobjc-arc -mmacosx-version-min=12.0 -I"$gpu" -c "$gpu/pion_gpu_metal.m" -o "$objdir/pion_gpu_metal.o" &
cc_pids+=("$!")
cc_rc=0
for cc_pid in "${cc_pids[@]}"; do
  wait "$cc_pid" || cc_rc=$?
done
test "$cc_rc" = 0
# ld includes debug-map paths and object mtimes in the UUID, even after strip.
# The small stub layout also fixes ObjC stub order on ld-27200.
objdir=$(cd "$objdir" && pwd -P)
ZERO_AR_DATE=1 clang -arch arm64 -dynamiclib -Wl,-objc_stubs_small -Xlinker -oso_prefix -Xlinker "$objdir/" -mmacosx-version-min=12.0 \
  "$objdir/zan_gpu.o" "$objdir/iv_wire.o" "$objdir/iv_metal.o" "$objdir/pion_gpu.o" "$objdir/pion_gpu_metal.o" \
  -framework Foundation -framework Metal -framework QuartzCore -framework CoreGraphics \
  -framework ImageIO -lz -Wl,-exported_symbol,_zan_gpu_v1 -Wl,-exported_symbol,_zan_gpu_v2 \
  -install_name @rpath/libzan_invar_gpu.dylib -o "$out"
if [[ -n "${ZAN_DSYM_OUT_DIR:-}" ]]; then
  mkdir -p "$ZAN_DSYM_OUT_DIR"
  dsymutil --oso-prepend-path "$objdir" "$out" -o "$ZAN_DSYM_OUT_DIR/$(basename "$out").dSYM"
fi
strip -S "$out"
codesign --remove-signature "$out"
codesign --force --sign - --identifier libzan_invar_gpu.dylib "$out"
