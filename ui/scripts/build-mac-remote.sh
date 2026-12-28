#!/usr/bin/env bash
set -euo pipefail

run_with_remote_lock() {
  local lock_file="$1"
  shift
  exec python3 -B -c '
import errno, fcntl, os, sys, time

lock_path = sys.argv[1]
cmd = sys.argv[2:]
timeout = float(os.environ.get("ZAN_REMOTE_LOCK_TIMEOUT_SECS", "300"))
poll = float(os.environ.get("ZAN_REMOTE_LOCK_POLL_SECS", "0.05"))
os.makedirs(os.path.dirname(os.path.abspath(lock_path)), exist_ok=True)
fd = os.open(lock_path, os.O_CREAT | os.O_RDWR, 0o644)
deadline = time.monotonic() + timeout
while True:
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        break
    except OSError as exc:
        if exc.errno not in (errno.EAGAIN, errno.EACCES, errno.EWOULDBLOCK):
            raise
        if time.monotonic() >= deadline:
            sys.stderr.write(f"timed out after {timeout:g}s waiting for lock {lock_path}\n")
            sys.exit(1)
        time.sleep(poll)
os.set_inheritable(fd, True)
os.execvp(cmd[0], cmd)
' "$lock_file" "$@"
}

build_remote_locked() {
  local out="${1:-ui/out/libzan_remote.dylib}"
  mkdir -p "$(dirname "$out")"
  # Keep the package at a deterministic path at the same depth so every dependency
  # (including the icon pack) resolves identically AND Pion's __PIONPROV manifest
  # records a stable relative package path across builds.
  local pkg="ui/packages/.remote"
  ZAN_REMOTE_PKG_DIR="$pkg"
  trap 'rm -rf "$ZAN_REMOTE_PKG_DIR"' EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM
  rm -rf "$pkg"
  mkdir -p "$pkg/src"
  local src
  for src in ui/packages/zan_shell/src/*.pion; do
    case "$src" in */local_host.pion|*_test.pion) continue ;; esac
    ln -s "$PWD/$src" "$pkg/src/"
  done
  ln -s "$PWD/ui/native/remote_host.pion" "$pkg/src/"
  # Shader sources are embedded (`include_str`), which reads no link that leaves the package.
  cp ui/packages/zan_shell/src/*.metal ui/packages/zan_shell/src/*.hlsl "$pkg/src/"
  sed -n '/^\[package\]/,/^\[/{ /^\[package\]/p; /^\[/!p; }
    /^\[dependencies\]/,/^\[dev-dependencies\]/{
      /^\[dev-dependencies\]/!{ /^host_gpu3d = /d; s/^host = .*$/host_remote = { path = "..\/..\/deps\/invar\/packages\/host_remote" }/; p; }
    }' ui/packages/zan_shell/pion.toml >"$pkg/pion.toml"
  # Precompile zan_remote.o locally with -gline-tables-only and pass it via
  # objects + -Wl,-oso_prefix,. so ZAN_DSYM_OUT_DIR can produce a matching-UUID
  # .dSYM (pionc's c_sources cache objects are not exposed to dsymutil).
  # Give the debug map a stable object name. ld hashes it into LC_UUID
  # before strip runs, and dsymutil needs the original object until then.
  export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-13.0}" ZERO_AR_DATE=1
  local cflags=(-O2)
  if [[ ${2:-} == --trace ]]; then cflags+=(-DZAN_TEST_ACTION_TRACE); fi
  python3 -B ui/scripts/cpp_host_harness.py --cas-compile -o "$pkg/zan_remote.o" -- \
    clang -DMBAhead=ZanRemoteAhead -DMBDrawn=ZanRemoteDrawn -arch arm64 -gline-tables-only -fdebug-compilation-dir=. \
    -fobjc-arc -fno-autolink -Iengine/overlay -Iengine/overlay/chrome/browser/ui/zan \
    -Iui/deps/invar/packages/host/native \
    -Iui/deps/invar/packages/host_remote/native "${cflags[@]}" -c ui/native/zan_remote.m -o "$pkg/zan_remote.o"
  python3 -B ui/scripts/cpp_host_harness.py --cas-compile -o "$pkg/apple_webview.o" -- \
    clang -arch arm64 -gline-tables-only -fdebug-compilation-dir=. \
    -fobjc-arc -fno-autolink -Iui/deps/invar/packages/host/compat \
    -Iui/deps/invar/packages/host/native "${cflags[@]}" -c ui/deps/invar/packages/host/native/apple_webview.m -o "$pkg/apple_webview.o"
  # Keep checkout paths out of the generated TOML. With the package as
  # working directory, ld expands -oso_prefix . to its physical path.
  cat >>"$pkg/pion.toml" <<'TOML'
[link.macos]
objects = ["zan_remote.o", "apple_webview.o"]
frameworks = ["WebKit"]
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
  local symbols
  symbols=$(nm -gjU "$out")
  [[ $symbols == _zan_remote_v1 ]] || { echo "unexpected remote exports" >&2; exit 1; }
}

main() {
  cd "$(dirname "${BASH_SOURCE[0]}")/../.."
  local script_path="$PWD/ui/scripts/build-mac-remote.sh"
  # Never unlink the lock file; every caller flocks the same stable inode so the OS
  # kernel holds exclusivity across the build script and all child processes.
  local lock="ui/packages/.remote.lock"
  run_with_remote_lock "$lock" bash -c 'set -euo pipefail; source "$1"; shift; build_remote_locked ${1+"$@"}' _ "$script_path" ${1+"$@"}
}

if [[ "${BASH_SOURCE[0]:-}" == "$0" ]]; then
  main "$@"
fi
