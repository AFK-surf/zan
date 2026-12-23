#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
out="${1:-ui/out/libzan_remote.dylib}"
mkdir -p "$(dirname "$out")"
# Keep the package at the same depth so every dependency, including the icon pack,
# resolves identically. Only the host provider and native entry point differ.
pkg=$(mktemp -d ui/packages/.remote.XXXXXX)
trap 'rm -rf "$pkg"' EXIT
mkdir "$pkg/src"
for src in ui/packages/zan_shell/src/*.pion; do
  case "$src" in */local_host.pion|*_test.pion) continue ;; esac
  ln -s "$PWD/$src" "$pkg/src/"
done
ln -s "$PWD/ui/native/remote_host.pion" "$pkg/src/"
# Shader sources are embedded (`include_str`), which reads no link that leaves the package.
cp ui/packages/zan_shell/src/*.metal ui/packages/zan_shell/src/*.hlsl "$pkg/src/"
sed -n '/^\[package\]/,/^\[link\]/{ /^\[link\]/!p; }
  /^\[dependencies\]/,/^\[dev-dependencies\]/{
    /^\[dev-dependencies\]/!{ /^host_gpu3d = /d; s/^host = .*$/host_remote = { path = "..\/..\/deps\/invar\/packages\/host_remote" }/; p; }
  }' ui/packages/zan_shell/pion.toml >"$pkg/pion.toml"
# Precompile zan_remote.o locally with -gline-tables-only and pass it via
# objects + -Wl,-oso_prefix,. so ZAN_DSYM_OUT_DIR can produce a matching-UUID
# .dSYM (pionc's c_sources cache objects are not exposed to dsymutil).
# Give the debug map a stable object name. ld hashes it into LC_UUID
# before strip runs, and dsymutil needs the original object until then.
export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-13.0}" ZERO_AR_DATE=1
cflags=(-O2)
if [[ ${2:-} == --trace ]]; then cflags+=(-DZAN_TEST_ACTION_TRACE); fi
ui/scripts/remote-cc -arch arm64 -gline-tables-only -fdebug-compilation-dir=. \
  -fobjc-arc -fno-autolink -Iengine/overlay -Iengine/overlay/chrome/browser/ui/zan \
  -Iui/deps/invar/packages/host_remote/native "${cflags[@]}" -c ui/native/zan_remote.m -o "$pkg/zan_remote.o"
# Keep checkout paths out of the generated TOML. With the package as
# working directory, ld expands -oso_prefix . to its physical path.
cat >>"$pkg/pion.toml" <<'TOML'
[link.macos]
objects = ["zan_remote.o"]
flags = ["-Wl,-oso_prefix,.", "-Wl,-install_name,@rpath/libzan_remote.dylib", "-Wl,-exported_symbol,_zan_remote_v1"]
TOML
cp ui/packages/zan_shell/pion.lock "$pkg/pion.lock"
# RTLD_LOCAL isolates C exports, but Objective-C class names are process-wide.
(
  export CC="$PWD/ui/scripts/remote-cc"
  pionc=${PIONC:-pionc}
  case "$pionc" in /*) ;; */*) pionc="$PWD/$pionc" ;; esac
  case "$out" in /*) ;; *) out="$PWD/$out" ;; esac
  # Link from "$pkg" so -Wl,-oso_prefix,. expands to the physical package directory for dsymutil --oso-prepend-path.
  cd "$pkg"
  "$pionc" build --jobs 2 --no-main --emit-cdylib "$out" .
)
if [[ -n "${ZAN_DSYM_OUT_DIR:-}" ]]; then
  mkdir -p "$ZAN_DSYM_OUT_DIR"
  dsymutil --oso-prepend-path "$PWD/$pkg" "$out" -o "$ZAN_DSYM_OUT_DIR/$(basename "$out").dSYM"
fi
strip -S "$out"
codesign --remove-signature "$out"
codesign --force --sign - --identifier libzan_remote.dylib "$out"
symbols=$(nm -gjU "$out")
[[ $symbols == _zan_remote_v1 ]] || { echo "unexpected remote exports" >&2; exit 1; }
