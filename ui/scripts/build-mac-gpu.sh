#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
host=ui/deps/invar/packages/host
out="${1:-ui/out/libzan_invar_gpu.dylib}"
mkdir -p "$(dirname "$out")"
# The 3D passes run on pion-native's gpu, at the revision Invar's pion.lock pins.
source "$host/remote/gpu_native.sh"
gpu=$(iv_resolve_gpu_native_dir "$PWD/ui/deps/invar")
objdir=$(mktemp -d)
trap 'rm -rf "$objdir"' EXIT
cflags=(-arch arm64 -O2 -gline-tables-only -Wall -Werror -mmacosx-version-min=12.0 \
  -Iengine/overlay/gpu/ipc/service/zan -I"$host/remote" -I"$host/native" -I"$host/compat" -I"$gpu")
clang "${cflags[@]}" -fobjc-arc -c ui/native/zan_gpu.c -o "$objdir/zan_gpu.o"
clang "${cflags[@]}" -c "$host/wire/iv_wire.c" -o "$objdir/iv_wire.o"
clang "${cflags[@]}" -fobjc-arc -c "$host/remote/iv_metal.m" -o "$objdir/iv_metal.o"
clang -arch arm64 -std=c11 -O2 -mmacosx-version-min=12.0 -I"$gpu" -c "$gpu/pion_gpu.c" -o "$objdir/pion_gpu.o"
clang -arch arm64 -O2 -fobjc-arc -mmacosx-version-min=12.0 -I"$gpu" -c "$gpu/pion_gpu_metal.m" -o "$objdir/pion_gpu_metal.o"
clang -arch arm64 -dynamiclib -mmacosx-version-min=12.0 \
  "$objdir/zan_gpu.o" "$objdir/iv_wire.o" "$objdir/iv_metal.o" "$objdir/pion_gpu.o" "$objdir/pion_gpu_metal.o" \
  -framework Foundation -framework Metal -framework QuartzCore -framework CoreGraphics \
  -framework ImageIO -lz -Wl,-exported_symbol,_zan_gpu_v1 -Wl,-exported_symbol,_zan_gpu_v2 \
  -install_name @rpath/libzan_invar_gpu.dylib -o "$out"
if [[ -n "${ZAN_DSYM_OUT_DIR:-}" ]]; then
  mkdir -p "$ZAN_DSYM_OUT_DIR"
  dsymutil "$out" -o "$ZAN_DSYM_OUT_DIR/$(basename "$out").dSYM"
fi
strip -S "$out"
