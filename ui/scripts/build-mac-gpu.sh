#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
host=ui/deps/invar/packages/host
out="${1:-ui/out/libzan_invar_gpu.dylib}"
mkdir -p "$(dirname "$out")"
clang -arch arm64 -O2 -Wall -Werror -fobjc-arc -dynamiclib -mmacosx-version-min=12.0 \
  -Iengine/overlay/gpu/ipc/service/zan -I"$host/remote" -I"$host/native" -I"$host/compat" \
  ui/native/zan_gpu.c "$host/wire/iv_wire.c" "$host/remote/iv_metal.m" \
  -framework Foundation -framework Metal -framework QuartzCore -framework CoreGraphics \
  -framework ImageIO -lz -Wl,-exported_symbol,_zan_gpu_v1 \
  -install_name @rpath/libzan_invar_gpu.dylib -o "$out"
