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
cat >>"$pkg/pion.toml" <<'TOML'
[link.macos]
c_sources = ["../../native/zan_remote.m"]
cc_flags = ["-O2", "-gline-tables-only", "-fobjc-arc", "-fno-autolink", "-I../../../engine/overlay", "-I../../../engine/overlay/chrome/browser/ui/zan", "-I../../deps/invar/packages/host_remote/native"]
flags = ["-Wl,-install_name,@rpath/libzan_remote.dylib", "-Wl,-exported_symbol,_zan_remote_v1"]
TOML
cp ui/packages/zan_shell/pion.lock "$pkg/pion.lock"
# RTLD_LOCAL isolates C exports, but Objective-C class names are process-wide.
# Use a fixed-path wrapper script so Pion's C-stub CAS key stays deterministic across runs.
if [[ ${2:-} == --trace ]]; then
  sed -i '' 's/^cc_flags = \[/cc_flags = ["-DZAN_TEST_ACTION_TRACE", /' "$pkg/pion.toml"
fi
CC="$PWD/ui/scripts/remote-cc" "${PIONC:-pionc}" build --jobs 2 --no-main --emit-cdylib "$out" "$pkg"
if [[ -n "${ZAN_DSYM_OUT_DIR:-}" ]]; then
  mkdir -p "$ZAN_DSYM_OUT_DIR"
  dsymutil "$out" -o "$ZAN_DSYM_OUT_DIR/$(basename "$out").dSYM"
fi
strip -S "$out"
symbols=$(nm -gjU "$out")
[[ $symbols == _zan_remote_v1 ]] || { echo "unexpected remote exports" >&2; exit 1; }
