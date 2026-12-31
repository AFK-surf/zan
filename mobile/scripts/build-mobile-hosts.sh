#!/usr/bin/env bash
# Reproducible Zan Mobile host packaging preflight & unsigned debug host builder.
#
# Usage:
#   bash mobile/scripts/build-mobile-hosts.sh --check-only
#   bash mobile/scripts/build-mobile-hosts.sh --self-test
#   bash mobile/scripts/build-mobile-hosts.sh --ios-sim [--out-dir <dir>]
#   bash mobile/scripts/build-mobile-hosts.sh --ios-device --unsigned [--out-dir <dir>]
#   bash mobile/scripts/build-mobile-hosts.sh --ios-device --profile <path.mobileprovision> [--install] [--device <udid>] [--sign-identity <id>] [--bundle-id <id>] [--team-id <id>] [--out-dir <dir>]
#   bash mobile/scripts/build-mobile-hosts.sh --android-apk [--install] [--serial <adb-serial>] [--print-android-sha1] [--out-dir <dir>]
#   bash mobile/scripts/build-mobile-hosts.sh --android-release [--install] [--serial <adb-serial>] [--print-android-sha1] [--out-dir <dir>]
#   bash mobile/scripts/build-mobile-hosts.sh --print-android-sha1 [--out-dir <dir>]
#   bash mobile/scripts/build-mobile-hosts.sh --ios-sim --android-apk [--out-dir <dir>]
#
# Output bundles produced by --ios-sim (ad-hoc signed simulator .app),
# --ios-device (unsigned verification or local development-signed .app), and
# --android-apk (Gradle assembleDebug .apk) are strictly local/debug
# verification artifacts and must never be treated as App Store / Play release builds.
# --android-release produces a locally signed release APK via Gradle assembleRelease
# using ZAN_ANDROID_KEYSTORE_* environment variables (never falls back to debug).
set -euo pipefail
set +x

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
MOBILE_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$MOBILE_DIR/.." && pwd)"
PKG_DIR="$MOBILE_DIR/packaging"
HOST_ENTRY_DIR="$PKG_DIR/host_entry"
OUT_DIR="${ZAN_MOBILE_OUT_DIR:-$REPO_ROOT/out/mobile-hosts}"

DO_CHECK=0
DO_IOS_SIM=0
DO_IOS_DEVICE=0
DO_ANDROID_APK=0
DO_ANDROID_RELEASE=0
DO_PRINT_ANDROID_SHA1=0
DO_INSTALL=0
IOS_UNSIGNED=0
IOS_DEVICE_ID=""
IOS_DEVICE_EXPLICIT=0
IOS_SIGN_IDENTITY=""
IOS_PROFILE=""
IOS_BUNDLE_ID="${ZAN_IOS_BUNDLE_ID:-}"
IOS_BUNDLE_ID_EXPLICIT=0
IOS_TEAM_ID=""
IOS_VERSION=""
IOS_BUILD=""
IOS_SIGNING_MODE="development"
IOS_SIGNING_MODE_EXPLICIT=0
ANDROID_SERIAL_ARG=""
ANDROID_SERIAL_EXPLICIT=0
TMP_ROOT=""
TMP_INVAR=""

cleanup() {
  if [ -n "$TMP_ROOT" ] && [ -d "$TMP_ROOT" ]; then
    rm -rf "$TMP_ROOT"
  fi
  if [ -n "$TMP_INVAR" ] && [ -d "$TMP_INVAR" ]; then
    rm -rf "$TMP_INVAR"
  fi
}
trap cleanup EXIT

ensure_tmp_root() {
  if [ -z "$TMP_ROOT" ]; then
    TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/zan-mobile-build.XXXXXX")"
  fi
}

run_oauth_stage_py() {
  python3 - "$@" <<'PY'
import json
import pathlib
import re
import shutil
import sys
import tempfile

GOOGLE_SUFFIX = ".apps.googleusercontent.com"
REVERSED_PREFIX = "com.googleusercontent.apps."
RFC3986_SCHEME_RE = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*$")
CLIENT_PREFIX_RE = re.compile(r"^[A-Za-z0-9](?:[A-Za-z0-9.-]*[A-Za-z0-9])?$")


def validate_google_client_id(val: str, label: str) -> str:
    if not val:
        raise ValueError(f"{label} must be non-empty")
    if not val.isascii() or any(ord(c) < 0x21 or ord(c) > 0x7E for c in val):
        raise ValueError(f"{label} contains whitespace, non-ASCII, or control characters")
    if '"' in val or "'" in val or "\\" in val or "_" in val:
        raise ValueError(f"{label} contains forbidden quotes, backslashes, or underscore placeholders")
    if not val.endswith(GOOGLE_SUFFIX):
        raise ValueError(f"{label} must end with {GOOGLE_SUFFIX}")
    prefix = val[: -len(GOOGLE_SUFFIX)]
    if not prefix or ".." in prefix or not CLIENT_PREFIX_RE.fullmatch(prefix):
        raise ValueError(f"{label} has invalid Google OAuth client ID prefix: {prefix!r}")
    return prefix


def resolve_oauth_values(ios_cid: str, ios_scheme: str, android_cid: str) -> tuple[str, str, str]:
    effective_ios_scheme = ""
    if ios_cid:
        prefix = validate_google_client_id(ios_cid, "ZAN_IOS_OAUTH_CLIENT_ID")
        derived = REVERSED_PREFIX + prefix
        if not RFC3986_SCHEME_RE.fullmatch(derived):
            raise ValueError(f"derived iOS reversed scheme is not valid RFC 3986: {derived!r}")
        if ios_scheme:
            if not RFC3986_SCHEME_RE.fullmatch(ios_scheme):
                raise ValueError(f"ZAN_IOS_OAUTH_REVERSED_SCHEME is not valid RFC 3986: {ios_scheme!r}")
            if ios_scheme != derived:
                raise ValueError(
                    f"ZAN_IOS_OAUTH_REVERSED_SCHEME ({ios_scheme!r}) does not match "
                    f"ZAN_IOS_OAUTH_CLIENT_ID ({ios_cid!r}); expected {derived!r}"
                )
        effective_ios_scheme = derived
    elif ios_scheme:
        raise ValueError(
            "ZAN_IOS_OAUTH_REVERSED_SCHEME cannot be set without ZAN_IOS_OAUTH_CLIENT_ID "
            "(provide both or set ZAN_IOS_OAUTH_CLIENT_ID alone to auto-derive the reversed scheme)"
        )

    if android_cid:
        validate_google_client_id(android_cid, "ZAN_ANDROID_OAUTH_CLIENT_ID")

    return ios_cid, effective_ios_scheme, android_cid


def rewrite_host_entry_toml(toml_text: str, host_entry_dir: pathlib.Path) -> str:
    out_lines: list[str] = []
    in_deps = False
    path_pat = re.compile(r'(\bpath\s*=\s*")([^"]+)(")')
    for line in toml_text.splitlines(keepends=True):
        stripped = line.split("#", 1)[0].strip()
        if stripped.startswith("["):
            in_deps = stripped == "[dependencies]"
        elif in_deps:
            def _repl(m: re.Match[str]) -> str:
                rel = m.group(2)
                p = pathlib.Path(rel)
                if p.is_absolute():
                    return m.group(0)
                abs_path = (host_entry_dir / p).resolve()
                return f'{m.group(1)}{abs_path.as_posix()}{m.group(3)}'

            line = path_pat.sub(_repl, line)
        out_lines.append(line)
    return "".join(out_lines)


def render_oauth_config_pion(ios_cid: str, ios_scheme: str, android_cid: str) -> str:
    return (
        "///| Build-time public OAuth client identifiers (never secrets).\n"
        "///| Generated in an isolated staged copy by `mobile/scripts/build-mobile-hosts.sh`.\n"
        f"pub fn build_ios_oauth_client_id() -> String {{ {json.dumps(ios_cid)} }}\n\n"
        f"pub fn build_ios_oauth_reversed_scheme() -> String {{ {json.dumps(ios_scheme)} }}\n\n"
        f"pub fn build_android_oauth_client_id() -> String {{ {json.dumps(android_cid)} }}\n"
    )


def stage_host_entry(
    host_entry_dir: pathlib.Path,
    dest_dir: pathlib.Path,
    ios_cid: str,
    ios_scheme: str,
    android_cid: str,
) -> tuple[str, str, str]:
    r_ios_cid, r_ios_scheme, r_android_cid = resolve_oauth_values(ios_cid, ios_scheme, android_cid)
    if dest_dir.exists():
        shutil.rmtree(dest_dir)
    try:
        dest_dir.mkdir(parents=True, exist_ok=True)
        shutil.copytree(host_entry_dir / "src", dest_dir / "src")
        native_dir = host_entry_dir / "native"
        if native_dir.is_dir():
            shutil.copytree(native_dir, dest_dir / "native")
        shutil.copyfile(host_entry_dir / "pion.lock", dest_dir / "pion.lock")
        orig_toml = (host_entry_dir / "pion.toml").read_text(encoding="utf-8")
        (dest_dir / "pion.toml").write_text(
            rewrite_host_entry_toml(orig_toml, host_entry_dir),
            encoding="utf-8",
        )
        (dest_dir / "src" / "oauth_config.pion").write_text(
            render_oauth_config_pion(r_ios_cid, r_ios_scheme, r_android_cid),
            encoding="utf-8",
        )
    except Exception:
        shutil.rmtree(dest_dir, ignore_errors=True)
        raise
    return r_ios_cid, r_ios_scheme, r_android_cid


def run_self_test(host_entry_dir: pathlib.Path) -> None:
    # 1. Auto-derive reversed scheme from valid iOS client ID
    cid, scheme, acid = resolve_oauth_values("12345-abc.apps.googleusercontent.com", "", "")
    assert cid == "12345-abc.apps.googleusercontent.com", f"unexpected ios_cid: {cid!r}"
    assert scheme == "com.googleusercontent.apps.12345-abc", f"unexpected derived scheme: {scheme!r}"
    assert acid == "", f"unexpected android_cid: {acid!r}"

    # 2. Mismatched iOS client ID & reversed scheme rejected (fail-closed)
    try:
        resolve_oauth_values(
            "12345-abc.apps.googleusercontent.com",
            "com.googleusercontent.apps.99999-wrong",
            "",
        )
    except ValueError:
        pass
    else:
        raise SystemExit("ERROR: mismatched ZAN_IOS_OAUTH_CLIENT_ID and ZAN_IOS_OAUTH_REVERSED_SCHEME was not rejected")

    # 3. Malformed client IDs (newline, quotes, underscore placeholder) rejected for both platforms
    bad_ids = [
        "12345-abc.apps.googleusercontent.com\n",
        '12345-"abc".apps.googleusercontent.com',
        "ZAN_IOS_OAUTH_CLIENT_PREFIX.apps.googleusercontent.com",
        "not-a-google-id",
    ]
    for bad in bad_ids:
        for args in ((bad, "", ""), ("", "", bad)):
            try:
                resolve_oauth_values(*args)
            except ValueError:
                pass
            else:
                raise SystemExit(f"ERROR: malformed client ID {bad!r} was not rejected for {args!r}")

    # 4. Isolated staging in TemporaryDirectory: exact literals, rewritten path deps, untouched lock & repo
    orig_toml_bytes = (host_entry_dir / "pion.toml").read_bytes()
    orig_lock_bytes = (host_entry_dir / "pion.lock").read_bytes()
    orig_oauth_bytes = (host_entry_dir / "src" / "oauth_config.pion").read_bytes()

    with tempfile.TemporaryDirectory(prefix="zan-oauth-stage-selftest-") as td:
        staged = pathlib.Path(td) / "host_entry"
        stage_host_entry(
            host_entry_dir,
            staged,
            "12345-abc.apps.googleusercontent.com",
            "",
            "67890-xyz.apps.googleusercontent.com",
        )
        oauth_text = (staged / "src" / "oauth_config.pion").read_text(encoding="utf-8")
        assert 'pub fn build_ios_oauth_client_id() -> String { "12345-abc.apps.googleusercontent.com" }' in oauth_text, oauth_text
        assert 'pub fn build_ios_oauth_reversed_scheme() -> String { "com.googleusercontent.apps.12345-abc" }' in oauth_text, oauth_text
        assert 'pub fn build_android_oauth_client_id() -> String { "67890-xyz.apps.googleusercontent.com" }' in oauth_text, oauth_text

        staged_toml = (staged / "pion.toml").read_text(encoding="utf-8")
        expected_core = (host_entry_dir / "../../packages/mobile_core").resolve().as_posix()
        expected_worker = (host_entry_dir / "../../packages/mobile_worker").resolve().as_posix()
        expected_app = (host_entry_dir / "../../packages/zan_mobile_app").resolve().as_posix()
        assert f'path = "{expected_core}"' in staged_toml, staged_toml
        assert f'path = "{expected_worker}"' in staged_toml, staged_toml
        assert f'path = "{expected_app}"' in staged_toml, staged_toml
        assert "../../packages/" not in staged_toml, staged_toml
        assert 'git = "https://github.com/AFK-surf/invar.git"' in staged_toml, staged_toml
        assert (staged / "pion.lock").read_bytes() == orig_lock_bytes, "staged pion.lock bytes drifted"
        if (host_entry_dir / "native").is_dir():
            for src_file in (host_entry_dir / "native").iterdir():
                if src_file.is_file():
                    staged_native = staged / "native" / src_file.name
                    assert staged_native.is_file(), f"staged native file missing: {src_file.name}"
                    assert staged_native.read_bytes() == src_file.read_bytes(), f"staged native bytes drifted: {src_file.name}"

    assert (host_entry_dir / "pion.toml").read_bytes() == orig_toml_bytes, "repo host_entry/pion.toml was mutated"
    assert (host_entry_dir / "pion.lock").read_bytes() == orig_lock_bytes, "repo host_entry/pion.lock was mutated"
    assert (host_entry_dir / "src" / "oauth_config.pion").read_bytes() == orig_oauth_bytes, "repo oauth_config.pion was mutated"
    print("OK: OAuth build-time config validation & isolated host_entry staging self-tests passed")


cmd = sys.argv[1]
try:
    if cmd == "resolve-ios-scheme":
        _, scheme, _ = resolve_oauth_values(sys.argv[2], sys.argv[3], sys.argv[4])
        print(scheme)
    elif cmd == "stage":
        stage_host_entry(
            pathlib.Path(sys.argv[2]),
            pathlib.Path(sys.argv[3]),
            sys.argv[4],
            sys.argv[5],
            sys.argv[6],
        )
    elif cmd == "self-test":
        run_self_test(pathlib.Path(sys.argv[2]))
    else:
        raise SystemExit(f"ERROR: unknown oauth stage command: {cmd}")
except ValueError as exc:
    raise SystemExit(f"ERROR: {exc}")
PY
}

prepare_host_entry_dir() {
  [ -n "$TMP_ROOT" ] || { echo "ERROR: TMP_ROOT must be initialized in parent shell before prepare_host_entry_dir" >&2; return 1; }
  if [ -n "${ZAN_IOS_OAUTH_CLIENT_ID:-}" ] || [ -n "${ZAN_IOS_OAUTH_REVERSED_SCHEME:-}" ] || [ -n "${ZAN_ANDROID_OAUTH_CLIENT_ID:-}" ]; then
    local staged_dir="$TMP_ROOT/host_entry"
    run_oauth_stage_py stage \
      "$HOST_ENTRY_DIR" \
      "$staged_dir" \
      "${ZAN_IOS_OAUTH_CLIENT_ID:-}" \
      "${ZAN_IOS_OAUTH_REVERSED_SCHEME:-}" \
      "${ZAN_ANDROID_OAUTH_CLIENT_ID:-}" || return $?
    echo "$staged_dir"
  else
    echo "$HOST_ENTRY_DIR"
  fi
}

test_prepare_host_entry_dir_fail_closed() {
  local probe_dir
  probe_dir="$(mktemp -d "${TMPDIR:-/tmp}/zan-oauth-stage-probe.XXXXXX")"
  local fake_entry="$probe_dir/fake_host_entry"
  local tmp_record="$probe_dir/tmp_root.txt"
  local marker="$probe_dir/after_marker"
  mkdir -p "$fake_entry/src/oauth_config.pion"
  cp "$HOST_ENTRY_DIR/pion.toml" "$fake_entry/pion.toml"
  cp "$HOST_ENTRY_DIR/pion.lock" "$fake_entry/pion.lock"

  local sub_rc=0
  local sub_out=""
  set +e
  sub_out="$(
    set -euo pipefail
set +x
    TMP_ROOT=""
    TMP_INVAR=""
    trap cleanup EXIT
    ensure_tmp_root
    printf '%s\n' "$TMP_ROOT" > "$tmp_record"
    HOST_ENTRY_DIR="$fake_entry"
    ZAN_IOS_OAUTH_CLIENT_ID="12345-abc.apps.googleusercontent.com"
    ZAN_IOS_OAUTH_REVERSED_SCHEME=""
    ZAN_ANDROID_OAUTH_CLIENT_ID=""
    build_entry_dir="$(prepare_host_entry_dir 2>/dev/null)"
    printf '%s\n' "$build_entry_dir"
    touch "$marker"
  )"
  sub_rc=$?
  set -e

  local recorded_tmp=""
  if [ -f "$tmp_record" ]; then
    recorded_tmp="$(cat "$tmp_record")"
  fi

  local fail_msg=""
  if [ "$sub_rc" -eq 0 ]; then
    fail_msg="prepare_host_entry_dir unexpectedly succeeded on oauth_config.pion write failure"
  elif [ -n "$sub_out" ]; then
    fail_msg="prepare_host_entry_dir emitted non-empty stdout on failure: '$sub_out'"
  elif [ -e "$marker" ]; then
    fail_msg="command substitution failure did not abort subsequent steps"
  elif [ -z "$recorded_tmp" ] || [ -e "$recorded_tmp" ]; then
    fail_msg="cleanup trap did not remove TMP_ROOT ('$recorded_tmp')"
  fi
  rm -rf "$probe_dir"
  if [ -n "$fail_msg" ]; then
    echo "ERROR: $fail_msg" >&2
    exit 1
  fi
  echo "OK: prepare_host_entry_dir fail-closed & TMP_ROOT cleanup regression check passed"
}

usage() {
  cat <<'EOF'
Usage: build-mobile-hosts.sh [--check-only|--self-test] [--ios-sim] [--ios-device ...] [--android-apk|--android-release] [--print-android-sha1] [--install] [--serial <adb-serial>] [--out-dir <dir>]

Options:
  --check-only             Run fast static manifest/plist/gradle/pin validation and offline self-tests.
  --self-test              Alias for --check-only.
  --ios-sim                Build unsigned (ad-hoc) iOS Simulator arm64 Zan.app bundle.
  --ios-device             Build iOS physical-device arm64 (iphoneos SDK) Zan.app bundle.
  --unsigned               With --ios-device: build unsigned Zan.app for compile verification only.
  --profile <path>         With --ios-device: path to development .mobileprovision profile.
  --sign-identity <id>     With --ios-device --profile: codesign identity name or SHA-1 (auto-matched by Team ID if omitted).
  --bundle-id <id>         Override iOS CFBundleIdentifier (validated against --profile if provided).
  --team-id <id>           Expected 10-character Apple Developer Team ID (validated against --profile).
  --ios-version <x.y.z>    With --ios-device: override staged Info.plist CFBundleShortVersionString.
  --ios-build <int>        With --ios-device: override staged Info.plist CFBundleVersion (positive integer).
  --ios-signing-mode <m>   With --ios-device: development (default) or distribution (AppIcon/PkgInfo/DT* metadata).
  --install                With --ios-device --profile (devicectl) or --android-apk/--android-release (adb install -r).
  --device <udid>          With --ios-device --profile --install: target physical iOS device UDID, CoreDevice ID, or name.
  --android-apk            Build Android arm64-v8a debug APK via Gradle (assembleDebug).
  --android-release        Build signed Android arm64-v8a release APK via Gradle (assembleRelease); requires ZAN_ANDROID_KEYSTORE_* env vars.
  --serial <adb-serial>    With --android-apk/--android-release --install: target adb device serial (adb -s <serial>).
  --print-android-sha1     Print Android signing certificate SHA-1 fingerprint (standalone or at end of Android APK build).
  --out-dir, --out <dir>   Output directory (default: out/mobile-hosts; cannot be empty or /).
EOF
}

resolve_canonical_file_path() {
  python3 -c 'import pathlib, sys; print(pathlib.Path(sys.argv[1]).resolve())' "$1"
}

validate_android_release_env() {
  set +x
  local missing=()
  local var_name val
  for var_name in \
    ZAN_ANDROID_KEYSTORE_PATH \
    ZAN_ANDROID_KEYSTORE_PASSWORD \
    ZAN_ANDROID_KEY_ALIAS \
    ZAN_ANDROID_KEY_PASSWORD; do
    val="${!var_name:-}"
    if [[ -z "${val//[[:space:]]/}" ]]; then
      missing+=("$var_name")
    fi
  done
  if [ "${#missing[@]}" -gt 0 ]; then
    echo "ERROR: --android-release requires all release signing environment variables (never falls back to debug signing); missing: ${missing[*]}" >&2
    exit 2
  fi
  if [ ! -f "$ZAN_ANDROID_KEYSTORE_PATH" ] || [ ! -r "$ZAN_ANDROID_KEYSTORE_PATH" ]; then
    echo "ERROR: ZAN_ANDROID_KEYSTORE_PATH does not exist or is not readable: $ZAN_ANDROID_KEYSTORE_PATH" >&2
    exit 2
  fi
  ZAN_ANDROID_KEYSTORE_PATH="$(resolve_canonical_file_path "$ZAN_ANDROID_KEYSTORE_PATH")"
  export ZAN_ANDROID_KEYSTORE_PATH
}

validate_ios_device_oauth_preflight() {
  if [ -z "${ZAN_IOS_OAUTH_CLIENT_ID:-}" ] && [ -z "${ZAN_IOS_OAUTH_REVERSED_SCHEME:-}" ]; then
    return 0
  fi
  local out=""
  if ! out="$(run_oauth_stage_py resolve-ios-scheme \
    "${ZAN_IOS_OAUTH_CLIENT_ID:-}" \
    "${ZAN_IOS_OAUTH_REVERSED_SCHEME:-}" \
    "" 2>&1)"; then
    printf '%s\n' "$out" >&2
    exit 2
  fi
}

validate_ios_bundle_id() {
  local bid="$1"
  if [[ ! "$bid" =~ ^[A-Za-z0-9-]+(\.[A-Za-z0-9-]+)+$ ]]; then
    echo "ERROR: invalid iOS bundle identifier '$bid' (expected reverse-DNS, e.g. surf.afk.zan)" >&2
    return 1
  fi
}

validate_ios_team_id() {
  local tid="$1"
  if [[ ! "$tid" =~ ^[A-Z0-9]{10}$ ]]; then
    echo "ERROR: invalid Apple Developer Team ID '$tid' (expected 10 uppercase alphanumeric characters)" >&2
    return 1
  fi
}

validate_ios_version() {
  local ver="$1"
  if [[ ! "$ver" =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]]; then
    echo "ERROR: invalid --ios-version '$ver' (expected strict semver major.minor.patch without leading zeros)" >&2
    return 1
  fi
}

validate_ios_build() {
  local bld="$1"
  if [[ ! "$bld" =~ ^[1-9][0-9]*$ ]]; then
    echo "ERROR: invalid --ios-build '$bld' (expected positive integer)" >&2
    return 1
  fi
}

validate_ios_signing_mode() {
  local mode="$1"
  case "$mode" in
    development|distribution) return 0 ;;
    *)
      echo "ERROR: invalid --ios-signing-mode '$mode' (expected development or distribution)" >&2
      return 1
      ;;
  esac
}

validate_ios_device_flags() {
  if [ "$DO_CHECK" -eq 1 ] && { [ "$DO_IOS_SIM" -eq 1 ] || [ "$DO_IOS_DEVICE" -eq 1 ] || [ "$DO_ANDROID_APK" -eq 1 ] || [ "$DO_ANDROID_RELEASE" -eq 1 ] || [ "$DO_PRINT_ANDROID_SHA1" -eq 1 ]; }; then
    echo "ERROR: --check-only/--self-test cannot be combined with build or print flags" >&2
    exit 2
  fi
  if [ "$DO_ANDROID_RELEASE" -eq 1 ]; then
    if [ "$DO_IOS_SIM" -eq 1 ] || [ "$DO_IOS_DEVICE" -eq 1 ] || [ "$DO_ANDROID_APK" -eq 1 ]; then
      echo "ERROR: --android-release cannot be combined with --ios-sim, --ios-device, or --android-apk" >&2
      exit 2
    fi
    validate_android_release_env
  fi
  if [ "$ANDROID_SERIAL_EXPLICIT" -eq 1 ]; then
    if [ "$DO_ANDROID_APK" -eq 0 ] && [ "$DO_ANDROID_RELEASE" -eq 0 ]; then
      echo "ERROR: --serial requires --android-apk or --android-release" >&2
      exit 2
    fi
    if [ "$DO_INSTALL" -eq 0 ]; then
      echo "ERROR: --serial requires --install" >&2
      exit 2
    fi
    if [[ -z "${ANDROID_SERIAL_ARG//[[:space:]]/}" ]]; then
      echo "ERROR: --serial must be non-empty" >&2
      exit 2
    fi
  fi
  if [ "$DO_PRINT_ANDROID_SHA1" -eq 1 ] && [ "$DO_ANDROID_APK" -eq 0 ] && [ "$DO_ANDROID_RELEASE" -eq 0 ] && { [ "$DO_IOS_SIM" -eq 1 ] || [ "$DO_IOS_DEVICE" -eq 1 ]; }; then
    echo "ERROR: --print-android-sha1 cannot be combined with iOS-only builds (pass --android-apk/--android-release or run --print-android-sha1 standalone)" >&2
    exit 2
  fi
  if [ "$DO_INSTALL" -eq 1 ] && [ "$DO_IOS_DEVICE" -eq 0 ] && [ "$DO_ANDROID_APK" -eq 0 ] && [ "$DO_ANDROID_RELEASE" -eq 0 ]; then
    echo "ERROR: --install requires --ios-device --profile, --android-apk, or --android-release" >&2
    exit 2
  fi
  if [ "$IOS_BUNDLE_ID_EXPLICIT" -eq 1 ] && [ "$DO_IOS_SIM" -eq 0 ] && [ "$DO_IOS_DEVICE" -eq 0 ]; then
    echo "ERROR: --bundle-id requires --ios-sim or --ios-device" >&2
    exit 2
  fi
  if [ -n "$IOS_BUNDLE_ID" ] && { [ "$DO_IOS_SIM" -eq 1 ] || [ "$DO_IOS_DEVICE" -eq 1 ] || [ "$IOS_BUNDLE_ID_EXPLICIT" -eq 1 ]; }; then
    validate_ios_bundle_id "$IOS_BUNDLE_ID" || exit 2
  fi
  if [ -n "$IOS_TEAM_ID" ]; then
    validate_ios_team_id "$IOS_TEAM_ID" || exit 2
  fi
  if [ -n "$IOS_VERSION" ]; then
    validate_ios_version "$IOS_VERSION" || exit 2
  fi
  if [ -n "$IOS_BUILD" ]; then
    validate_ios_build "$IOS_BUILD" || exit 2
  fi
  validate_ios_signing_mode "$IOS_SIGNING_MODE" || exit 2
  if [ "$DO_IOS_DEVICE" -eq 0 ]; then
    if [ "$IOS_UNSIGNED" -eq 1 ] || [ "$IOS_DEVICE_EXPLICIT" -eq 1 ] || [ -n "$IOS_SIGN_IDENTITY" ] || [ -n "$IOS_PROFILE" ] || [ -n "$IOS_TEAM_ID" ] || [ -n "$IOS_VERSION" ] || [ -n "$IOS_BUILD" ] || [ "$IOS_SIGNING_MODE_EXPLICIT" -eq 1 ]; then
      echo "ERROR: --unsigned, --profile, --sign-identity, --team-id, --ios-version, --ios-build, --ios-signing-mode, and --device require --ios-device" >&2
      exit 2
    fi
    return 0
  fi
  if [ "$IOS_SIGNING_MODE" = "distribution" ] && [ "$IOS_UNSIGNED" -eq 0 ]; then
    echo "ERROR: --ios-signing-mode distribution requires --unsigned (sign the staged Zan.app with mobile/scripts/ios-testflight-sign.sh)" >&2
    exit 2
  fi
  if [ "$IOS_DEVICE_EXPLICIT" -eq 1 ]; then
    if [ "$DO_INSTALL" -eq 0 ]; then
      echo "ERROR: --device requires --install" >&2
      exit 2
    fi
    if [[ -z "${IOS_DEVICE_ID// /}" ]]; then
      echo "ERROR: --device must be non-empty" >&2
      exit 2
    fi
  fi
  if [ "$IOS_UNSIGNED" -eq 1 ]; then
    if [ -n "$IOS_PROFILE" ] || [ -n "$IOS_SIGN_IDENTITY" ] || [ "$DO_INSTALL" -eq 1 ]; then
      echo "ERROR: --unsigned cannot be combined with --profile, --sign-identity, or --install" >&2
      exit 2
    fi
  elif [ -z "$IOS_PROFILE" ]; then
    cat >&2 <<'EOF'
ERROR: --ios-device requires either --profile <path.mobileprovision> (for device signing/install) or --unsigned (for compile verification only).

To obtain a local development provisioning profile in 1 step:
  1. Open Xcode -> Settings -> Accounts -> select your Apple ID/Team -> Download Manual Profiles
     (or build an empty iOS App target once with Automatically Manage Signing for your bundle ID).
  2. Locate the .mobileprovision file under ~/Library/Developer/Xcode/UserData/Provisioning Profiles/
     (or ~/Library/MobileDevice/Provisioning Profiles/) and re-run:
       bash mobile/scripts/build-mobile-hosts.sh --ios-device --profile <path.mobileprovision> --install
EOF
    exit 2
  fi
  validate_ios_device_oauth_preflight
}

run_ios_device_py() {
  python3 - "$@" <<'PY'
from __future__ import annotations
import datetime, fnmatch, hashlib, json, pathlib, plistlib, re, sys

BUNDLE_ID_RE = re.compile(r"^[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)+$")
TEAM_ID_RE = re.compile(r"^[A-Z0-9]{10}$")
IDENTITY_RE = re.compile(r'^\s*\d+\)\s+([0-9A-Fa-f]{40})\s+"([^"]+)"\s*$')


def extract_profile_cert_sha1s(profile: dict) -> set[str]:
    certs = profile.get("DeveloperCertificates")
    if not isinstance(certs, list) or not certs:
        raise ValueError("provisioning profile is missing DeveloperCertificates")
    sha1s = {hashlib.sha1(bytes(c)).hexdigest().upper() for c in certs if isinstance(c, (bytes, bytearray)) and c}
    if not sha1s:
        raise ValueError("provisioning profile DeveloperCertificates contains no valid certificate data")
    return sha1s


def parse_profile_dict(profile: dict, req_team: str, req_bundle_id: str, now_utc=None) -> tuple[str, str, dict]:
    if not isinstance(profile, dict):
        raise ValueError("provisioning profile payload is not a plist dictionary")
    now = now_utc or datetime.datetime.now(datetime.timezone.utc)
    exp = profile.get("ExpirationDate")
    if not isinstance(exp, datetime.datetime):
        raise ValueError("provisioning profile is missing ExpirationDate")
    exp_utc = exp if exp.tzinfo is not None else exp.replace(tzinfo=datetime.timezone.utc)
    if exp_utc <= now:
        raise ValueError(f"provisioning profile expired at {exp_utc.isoformat()}")
    ent = profile.get("Entitlements")
    if not isinstance(ent, dict):
        raise ValueError("provisioning profile is missing Entitlements dictionary")
    if ent.get("get-task-allow") is not True:
        raise ValueError("provisioning profile must be a development profile (Entitlements.get-task-allow != true)")
    prov_devices = [d.strip() for d in (profile.get("ProvisionedDevices") or []) if isinstance(d, str) and d.strip()]
    if profile.get("ProvisionsAllDevices") is not True and not prov_devices:
        raise ValueError("provisioning profile must list ProvisionedDevices or set ProvisionsAllDevices=true")
    extract_profile_cert_sha1s(profile)
    tids = profile.get("TeamIdentifier") or []
    tid = tids[0].strip() if (isinstance(tids, list) and tids and isinstance(tids[0], str)) else ""
    if not tid:
        tid = str(ent.get("com.apple.developer.team-identifier", "")).strip()
    if not TEAM_ID_RE.fullmatch(tid):
        raise ValueError(f"provisioning profile has invalid or missing TeamIdentifier: {tid!r}")
    if req_team and req_team != tid:
        raise ValueError(f"--team-id ({req_team}) does not match profile TeamIdentifier ({tid})")
    app_id = ent.get("application-identifier")
    if not isinstance(app_id, str) or not app_id.startswith(tid + "."):
        raise ValueError(f"profile Entitlements.application-identifier ({app_id!r}) does not start with '{tid}.'")
    pat = app_id[len(tid) + 1 :]
    if not pat:
        raise ValueError("profile application-identifier has empty bundle suffix")
    if req_bundle_id:
        if not BUNDLE_ID_RE.fullmatch(req_bundle_id):
            raise ValueError(f"invalid iOS bundle identifier: {req_bundle_id!r}")
        if ("*" in pat and not fnmatch.fnmatchcase(req_bundle_id, pat)) or ("*" not in pat and req_bundle_id != pat):
            raise ValueError(f"--bundle-id ({req_bundle_id}) does not match profile pattern ({pat})")
        bid = req_bundle_id
    elif "*" in pat:
        if fnmatch.fnmatchcase("surf.afk.zan", pat):
            bid = "surf.afk.zan"
        else:
            raise ValueError(f"wildcard profile ({pat}) does not match default 'surf.afk.zan'; pass --bundle-id")
    else:
        if not BUNDLE_ID_RE.fullmatch(pat):
            raise ValueError(f"profile bundle ID is invalid: {pat!r}")
        bid = pat
    out_ent = {
        "application-identifier": f"{tid}.{bid}",
        "com.apple.developer.team-identifier": tid,
        "get-task-allow": True,
        "keychain-access-groups": [f"{tid}.{bid}"],
    }
    if isinstance(ent.get("com.apple.developer.web-browser"), bool):
        out_ent["com.apple.developer.web-browser"] = ent["com.apple.developer.web-browser"]
    return tid, bid, out_ent


def match_signing_identity(find_identity_output: str, profile: dict, requested_id: str) -> str:
    allowed = extract_profile_cert_sha1s(profile)
    valid, seen = [], set()
    for line in find_identity_output.splitlines():
        if "(CSSMERR_" in line:
            continue
        m = IDENTITY_RE.match(line)
        if m and m.group(1).upper() not in seen:
            seen.add(m.group(1).upper())
            valid.append((m.group(1).upper(), m.group(2)))
    if requested_id:
        req_u = requested_id.strip().upper()
        req_s = requested_id.strip()
        found = [(s, n) for s, n in valid if s == req_u or n == req_s]
        if not found:
            raise ValueError(f"--sign-identity {requested_id!r} not found among valid codesigning identities in keychain")
        if len(found) > 1:
            listing = "\n".join(f"  - {s}  {n}" for s, n in found)
            raise ValueError(f"--sign-identity {requested_id!r} matches multiple identities; pass 40-char SHA-1:\n{listing}")
        if found[0][0] not in allowed:
            raise ValueError(f"--sign-identity {requested_id!r} ({found[0][0]}) is not in profile DeveloperCertificates")
        return found[0][0]
    matches = [(s, n) for s, n in valid if s in allowed]
    if not matches:
        raise ValueError(
            "no valid keychain codesigning identity matches profile DeveloperCertificates; "
            "install the matching Apple Development certificate or pass --sign-identity <SHA-1|name>"
        )
    if len(matches) > 1:
        listing = "\n".join(f"  - {s}  {n}" for s, n in matches)
        raise ValueError(f"multiple keychain identities match profile DeveloperCertificates; pass --sign-identity:\n{listing}")
    return matches[0][0]


def check_device_provisioned(profile: dict, target_udid: str) -> None:
    if profile.get("ProvisionsAllDevices") is True:
        return
    prov = {d.strip().lower() for d in (profile.get("ProvisionedDevices") or []) if isinstance(d, str) and d.strip()}
    if target_udid.strip().lower() not in prov:
        raise ValueError(f"target device UDID {target_udid!r} is not listed in provisioning profile ProvisionedDevices")


def _extract_device_info(dev: dict) -> dict:
    props = dev.get("properties") if isinstance(dev.get("properties"), dict) else {}
    hw = props.get("hardware") or dev.get("hardwareProperties") or {}
    conn = props.get("connection") or dev.get("connectionProperties") or {}
    state = props.get("state") or dev.get("deviceProperties") or {}
    udid = str(hw.get("udid") or dev.get("identifier") or "").strip()
    return {
        "udid": udid,
        "core_id": str(dev.get("identifier") or udid).strip(),
        "name": str(state.get("name") or dev.get("name") or udid).strip(),
        "model": str(hw.get("marketingName") or hw.get("productType") or "iOS Device").strip(),
        "reality": str(hw.get("reality") or "").strip().lower(),
        "platform": str(hw.get("platform") or "").strip().lower(),
        "conn_state": str(conn.get("state") or conn.get("tunnelState") or "").strip().lower(),
        "transport": str(conn.get("transportType") or "").strip().lower(),
        "pairing": str(conn.get("pairingState") or "").strip().lower(),
    }


def _validate_explicit_device(dev: dict) -> tuple[str, str]:
    if dev["pairing"] not in ("", "paired"):
        raise ValueError(f"requested device {dev['name']} ({dev['udid']}) is not paired (pairingState={dev['pairing']})")
    if dev["conn_state"] == "unavailable":
        raise ValueError(f"requested device {dev['name']} ({dev['udid']}) is unavailable")
    if dev["conn_state"] == "disconnected" and dev["transport"] != "wired":
        raise ValueError(
            f"requested device {dev['name']} ({dev['udid']}) is disconnected (transport={dev['transport'] or 'unknown'}); connect via USB"
        )
    return dev["udid"], dev["name"]


def select_ios_device(devicectl_data: dict, requested: str) -> tuple[str, str]:
    raw = (devicectl_data.get("result") or {}).get("devices") or []
    phys = [i for i in (_extract_device_info(d) for d in raw if isinstance(d, dict)) if i["reality"] == "physical" and i["platform"] == "ios" and i["udid"]]
    fmt_list = lambda xs: "\n".join(f"  - {d['name']} ({d['model']}, UDID={d['udid']}, state={d['conn_state'] or 'unknown'})" for d in xs)
    if requested:
        for i in phys:
            if requested in (i["udid"], i["core_id"]):
                return _validate_explicit_device(i)
        by_name = [i for i in phys if i["name"].lower() == requested.lower()]
        if len(by_name) == 1:
            return _validate_explicit_device(by_name[0])
        if len(by_name) > 1:
            raise ValueError(f"multiple physical iOS devices named {requested!r}; pass --device <udid>:\n{fmt_list(by_name)}")
        msg = f"requested device {requested!r} not found"
        raise ValueError(f"{msg} among physical iOS devices:\n{fmt_list(phys)}" if phys else f"{msg} (no physical iOS devices detected)")
    cands = [d for d in phys if d["conn_state"] in ("connected", "available") and d["pairing"] in ("", "paired")]
    if not cands:
        raise ValueError("no connected physical iOS device found via 'xcrun devicectl list devices'; connect via USB, unlock, trust Mac, enable Developer Mode")
    if len(cands) > 1:
        raise ValueError(f"multiple physical iOS devices connected; pass --device <udid>:\n{fmt_list(cands)}")
    return cands[0]["udid"], cands[0]["name"]


cmd = sys.argv[1]
try:
    if cmd == "parse-profile":
        with pathlib.Path(sys.argv[2]).open("rb") as f:
            prof = plistlib.load(f)
        now_utc = datetime.datetime.fromisoformat(sys.argv[6]) if len(sys.argv) > 6 and sys.argv[6] else None
        tid, bid, ent = parse_profile_dict(prof, sys.argv[3], sys.argv[4], now_utc)
        with pathlib.Path(sys.argv[5]).open("wb") as f:
            plistlib.dump(ent, f, fmt=plistlib.FMT_XML)
        print(f"{tid}\t{bid}")
    elif cmd == "match-identity":
        ids_text = pathlib.Path(sys.argv[2]).read_text(encoding="utf-8")
        with pathlib.Path(sys.argv[3]).open("rb") as f:
            prof = plistlib.load(f)
        req_id = sys.argv[4] if len(sys.argv) > 4 else ""
        print(match_signing_identity(ids_text, prof, req_id))
    elif cmd == "select-device":
        udid, name = select_ios_device(json.loads(pathlib.Path(sys.argv[2]).read_text(encoding="utf-8")), sys.argv[3] if len(sys.argv) > 3 else "")
        print(f"{udid}\t{name}")
    elif cmd == "check-device-provisioned":
        with pathlib.Path(sys.argv[2]).open("rb") as f:
            prof = plistlib.load(f)
        check_device_provisioned(prof, sys.argv[3])
    else:
        raise SystemExit(f"ERROR: unknown ios-device command: {cmd}")
except ValueError as exc:
    raise SystemExit(f"ERROR: {exc}")
PY
}

test_ios_device_shell_paths() {
  ensure_tmp_root
  local td="$TMP_ROOT/ios-dev-test"
  rm -rf "$td"
  mkdir -p "$td"
  local fail_msg=""
  python3 - "$td" <<'PY'
import datetime, hashlib, json, pathlib, plistlib, sys
td = pathlib.Path(sys.argv[1])
cert_org = b"FAKE-DER-ORG-DEV-CERT-1"
cert_other = b"FAKE-DER-OTHER-CERT-2"
sha_org = hashlib.sha1(cert_org).hexdigest().upper()
sha_other = hashlib.sha1(cert_other).hexdigest().upper()
future = datetime.datetime(2027, 6, 1, tzinfo=datetime.timezone.utc)
past = datetime.datetime(2025, 6, 1, tzinfo=datetime.timezone.utc)
base = {
    "TeamIdentifier": ["ABCDE12345"],
    "ExpirationDate": future,
    "DeveloperCertificates": [cert_org],
    "ProvisionedDevices": ["00008110-0001"],
    "Entitlements": {
        "application-identifier": "ABCDE12345.surf.afk.*",
        "com.apple.developer.team-identifier": "ABCDE12345",
        "get-task-allow": True,
        "keychain-access-groups": ["ABCDE12345.*"],
        "com.apple.developer.web-browser": True,
    },
}
def dump_p(name, obj):
    with (td / name).open("wb") as f:
        plistlib.dump(obj, f, fmt=plistlib.FMT_XML)
dump_p("wild.plist", base)
dump_p("expired.plist", {**base, "ExpirationDate": past})
dump_p("no_exp.plist", {k: v for k, v in base.items() if k != "ExpirationDate"})
dump_p("non_dev.plist", {**base, "Entitlements": {**base["Entitlements"], "get-task-allow": False}})
dump_p("no_devs.plist", {k: v for k, v in base.items() if k != "ProvisionedDevices"})
dump_p("all_devs.plist", {**{k: v for k, v in base.items() if k != "ProvisionedDevices"}, "ProvisionsAllDevices": True})
(td / "ids.txt").write_text(
    f'  1) {sha_org} "Apple Development: Member Name (MEMBERID12)"\n'
    f'  2) {sha_other} "Apple Development: Other Cert (OTHERID999)"\n'
    f'  3) {"3"*40} "Apple Development: Revoked (MEMBERID12)" (CSSMERR_TP_CERT_REVOKED)\n',
    encoding="utf-8",
)
(td / "sha_org.txt").write_text(sha_org, encoding="utf-8")
(td / "sha_other.txt").write_text(sha_other, encoding="utf-8")
sim = {"identifier": "SIM-1", "properties": {"hardware": {"udid": "SIM-1", "reality": "simulated", "platform": "iOS"}, "connection": {"state": "connected", "pairingState": "paired"}, "state": {"name": "Sim"}}}
p1 = {"identifier": "C-1", "properties": {"hardware": {"udid": "00008110-0001", "reality": "physical", "platform": "iOS", "marketingName": "iPhone"}, "connection": {"state": "connected", "pairingState": "paired"}, "state": {"name": "Dev iPhone"}}}
p2 = {"identifier": "C-2", "hardwareProperties": {"udid": "00008110-0002", "reality": "physical", "platform": "iOS", "marketingName": "iPhone"}, "connectionProperties": {"tunnelState": "connected", "pairingState": "paired"}, "deviceProperties": {"name": "Dev iPhone"}}
p_off = {"identifier": "C-3", "properties": {"hardware": {"udid": "00008110-0003", "reality": "physical", "platform": "iOS"}, "connection": {"state": "disconnected", "transportType": "localNetwork", "pairingState": "paired"}, "state": {"name": "Offline iPhone"}}}
p_unav = {"identifier": "C-4", "properties": {"hardware": {"udid": "00008110-UNAV", "reality": "physical", "platform": "iOS"}, "connection": {"state": "unavailable", "transportType": "wired", "pairingState": "paired"}, "state": {"name": "Unavail iPhone"}}}
p_unpr = {"identifier": "C-5", "properties": {"hardware": {"udid": "00008110-UNPR", "reality": "physical", "platform": "iOS"}, "connection": {"state": "connected", "transportType": "wired", "pairingState": "unpaired"}, "state": {"name": "Unpaired iPhone"}}}
p_wire = {"identifier": "C-6", "properties": {"hardware": {"udid": "00008110-WIRE", "reality": "physical", "platform": "iOS"}, "connection": {"state": "disconnected", "transportType": "wired", "pairingState": "paired"}, "state": {"name": "Wired iPhone"}}}
(td / "dev_one.json").write_text(json.dumps({"result": {"devices": [sim, p1, p_off]}}), encoding="utf-8")
(td / "dev_dup.json").write_text(json.dumps({"result": {"devices": [p1, p2]}}), encoding="utf-8")
(td / "dev_off.json").write_text(json.dumps({"result": {"devices": [sim, p_off, p_unav, p_unpr, p_wire]}}), encoding="utf-8")
PY

  local sha_org sha_other out
  sha_org="$(cat "$td/sha_org.txt")"
  sha_other="$(cat "$td/sha_other.txt")"

  # Real shell path: parse-profile + verify concrete entitlements plist on disk
  out="$(run_ios_device_py parse-profile "$td/wild.plist" "ABCDE12345" "surf.afk.zan.dev" "$td/ent.plist" "2026-06-01T00:00:00+00:00")"
  [ "$out" = $'ABCDE12345\tsurf.afk.zan.dev' ] || fail_msg="unexpected parse-profile output: $out"
  if [ -z "$fail_msg" ]; then
    python3 - "$td/ent.plist" <<'PY' || fail_msg="concrete entitlements.plist check failed"
import pathlib, plistlib, sys
ent = plistlib.load(pathlib.Path(sys.argv[1]).open("rb"))
assert ent == {
    "application-identifier": "ABCDE12345.surf.afk.zan.dev",
    "com.apple.developer.team-identifier": "ABCDE12345",
    "get-task-allow": True,
    "keychain-access-groups": ["ABCDE12345.surf.afk.zan.dev"],
    "com.apple.developer.web-browser": True,
}, ent
PY
  fi
  for bad_p in expired.plist no_exp.plist non_dev.plist no_devs.plist; do
    if [ -z "$fail_msg" ] && run_ios_device_py parse-profile "$td/$bad_p" "" "" "$td/bad.plist" "2026-06-01T00:00:00+00:00" >/dev/null 2>&1; then
      fail_msg="parse-profile unexpectedly accepted $bad_p"
    fi
  done

  # Real shell path: org-team DeveloperCertificates SHA-1 matching (file arg, no stdin)
  if [ -z "$fail_msg" ]; then
    out="$(run_ios_device_py match-identity "$td/ids.txt" "$td/wild.plist" "")"
    [ "$out" = "$sha_org" ] || fail_msg="org-team match-identity expected $sha_org, got $out"
  fi
  if [ -z "$fail_msg" ]; then
    out="$(run_ios_device_py match-identity "$td/ids.txt" "$td/wild.plist" "Apple Development: Member Name (MEMBERID12)")"
    [ "$out" = "$sha_org" ] || fail_msg="explicit match-identity expected $sha_org, got $out"
  fi
  if [ -z "$fail_msg" ] && run_ios_device_py match-identity "$td/ids.txt" "$td/wild.plist" "$sha_other" >/dev/null 2>&1; then
    fail_msg="match-identity unexpectedly accepted cert not in DeveloperCertificates"
  fi

  # Real shell path: select-device (connected only, duplicate name rejected) & ProvisionedDevices check
  if [ -z "$fail_msg" ]; then
    out="$(run_ios_device_py select-device "$td/dev_one.json" "")"
    [ "$out" = $'00008110-0001\tDev iPhone' ] || fail_msg="select-device expected 00008110-0001, got $out"
  fi
  if [ -z "$fail_msg" ] && run_ios_device_py select-device "$td/dev_off.json" "" >/dev/null 2>&1; then
    fail_msg="select-device unexpectedly accepted disconnected device"
  fi
  if [ -z "$fail_msg" ] && run_ios_device_py select-device "$td/dev_dup.json" "Dev iPhone" >/dev/null 2>&1; then
    fail_msg="select-device unexpectedly accepted ambiguous duplicate device name"
  fi
  for bad_dev in "00008110-UNAV" "00008110-UNPR" "00008110-0003"; do
    if [ -z "$fail_msg" ] && run_ios_device_py select-device "$td/dev_off.json" "$bad_dev" >/dev/null 2>&1; then
      fail_msg="select-device unexpectedly accepted explicit device $bad_dev"
    fi
  done
  if [ -z "$fail_msg" ]; then
    out="$(run_ios_device_py select-device "$td/dev_off.json" "00008110-WIRE")"
    [ "$out" = $'00008110-WIRE\tWired iPhone' ] || fail_msg="select-device rejected paired wired disconnected device: $out"
  fi
  if [ -z "$fail_msg" ]; then
    run_ios_device_py check-device-provisioned "$td/wild.plist" "00008110-0001" || fail_msg="provisioned device rejected"
    run_ios_device_py check-device-provisioned "$td/all_devs.plist" "00008110-9999" || fail_msg="ProvisionsAllDevices rejected"
  fi
  if [ -z "$fail_msg" ] && run_ios_device_py check-device-provisioned "$td/wild.plist" "00008110-0002" >/dev/null 2>&1; then
    fail_msg="check-device-provisioned unexpectedly accepted unprovisioned device"
  fi

  rm -rf "$td"
  if [ -n "$fail_msg" ]; then
    echo "ERROR: $fail_msg" >&2
    exit 1
  fi
  echo "OK: iOS device real shell-path profile, org-team SHA-1 identity, entitlements, and device checks passed"
}

test_ios_device_cli_validation() {
  local rc out=""
  set +e
  out="$(ZAN_IOS_BUNDLE_ID="" bash "$0" --ios-device 2>&1)"
  rc=$?
  set -e
  if [ "$rc" -ne 2 ] || [[ "$out" != *"Provisioning Profiles"* ]]; then
    echo "ERROR: expected exit 2 with Xcode profile guidance for '--ios-device', got rc=$rc" >&2
    exit 1
  fi
  for bad_args in \
    "--check-only --ios-device --unsigned" \
    "--check-only --ios-sim" \
    "--ios-device --unsigned --install" \
    "--ios-device --unsigned --profile /nonexistent.mobileprovision" \
    "--install" \
    "--ios-device --unsigned --team-id bad" \
    "--ios-device --unsigned --bundle-id invalid_bundle" \
    "--ios-device --unsigned --ios-version 1.0" \
    "--ios-device --unsigned --ios-version 01.0.0" \
    "--ios-device --unsigned --ios-build 0" \
    "--ios-device --unsigned --ios-signing-mode enterprise" \
    "--ios-device --profile /nonexistent.mobileprovision --ios-signing-mode distribution" \
    "--ios-sim --ios-version 0.1.0" \
    "--ios-sim --ios-build 42" \
    "--ios-sim --ios-signing-mode distribution"; do
    rc=0
    # shellcheck disable=SC2086
    ZAN_IOS_BUNDLE_ID="" bash "$0" $bad_args >/dev/null 2>&1 || rc=$?
    if [ "$rc" -ne 2 ]; then
      echo "ERROR: expected exit code 2 for 'build-mobile-hosts.sh $bad_args', got $rc" >&2
      exit 1
    fi
  done
  rc=0
  ZAN_IOS_BUNDLE_ID="" bash "$0" --ios-device --profile /nonexistent.mobileprovision --install --device "" >/dev/null 2>&1 || rc=$?
  if [ "$rc" -ne 2 ]; then
    echo "ERROR: expected exit code 2 for empty --device '', got $rc" >&2
    exit 1
  fi
  # Ensure invalid ZAN_IOS_BUNDLE_ID does not break non-iOS (--android-apk) flag validation.
  (
    DO_CHECK=0 DO_IOS_SIM=0 DO_IOS_DEVICE=0 DO_ANDROID_APK=1 DO_ANDROID_RELEASE=0 DO_PRINT_ANDROID_SHA1=0
    IOS_BUNDLE_ID="invalid_ios_bundle" IOS_BUNDLE_ID_EXPLICIT=0
    IOS_UNSIGNED=0 DO_INSTALL=0 IOS_DEVICE_EXPLICIT=0 IOS_DEVICE_ID="" IOS_SIGN_IDENTITY="" IOS_PROFILE="" IOS_TEAM_ID=""
    IOS_VERSION="" IOS_BUILD="" IOS_SIGNING_MODE="development" IOS_SIGNING_MODE_EXPLICIT=0
    ANDROID_SERIAL_EXPLICIT=0 ANDROID_SERIAL_ARG=""
    validate_ios_device_flags
  ) || { echo "ERROR: invalid ZAN_IOS_BUNDLE_ID unexpectedly broke --android-apk validation" >&2; exit 1; }
  # Ensure simulator Info.plist staging ignores device distribution globals when --ios-sim & --ios-device are combined.
  ensure_tmp_root
  local sim_iso_dir="$TMP_ROOT/sim-iso-test"
  rm -rf "$sim_iso_dir"
  mkdir -p "$sim_iso_dir/Zan.app"
  (
    IOS_SIGNING_MODE="distribution" IOS_VERSION="9.9.9" IOS_BUILD="99999"
    otool() { printf '/usr/lib/libSystem.B.dylib\n'; }
    nm() { printf '_main\n'; }
    stage_ios_info_plist_and_verify "$sim_iso_dir/Zan.app" "$sim_iso_dir/Zan.app/Zan" "surf.afk.zan" ""
  )
  python3 - "$sim_iso_dir/Zan.app/Info.plist" "$sim_iso_dir/Zan.app" <<'PY'
import pathlib, plistlib, sys
info = plistlib.load(pathlib.Path(sys.argv[1]).open("rb"))
app_dir = pathlib.Path(sys.argv[2])
for forbidden in ("DTPlatformName", "DTSDKName", "CFBundleIconName"):
    assert forbidden not in info, f"simulator Info.plist unexpectedly received {forbidden}: {info[forbidden]!r}"
assert info.get("CFBundleShortVersionString") != "9.9.9", "simulator Info.plist leaked --ios-version"
assert info.get("CFBundleVersion") != "99999", "simulator Info.plist leaked --ios-build"
assert not (app_dir / "PkgInfo").exists(), "simulator bundle unexpectedly received PkgInfo"
assert not (app_dir / "Assets.car").exists(), "simulator bundle unexpectedly received Assets.car"
PY
  rm -rf "$sim_iso_dir"
  echo "OK: iOS device CLI flag validation negative checks passed"
}

test_android_self_install_and_ios_oauth_preflight() {
  ensure_tmp_root
  local td="$TMP_ROOT/android-self-install-test"
  rm -rf "$td"
  mkdir -p "$td/bin"
  local fake_ks="$td/release.jks"
  local fake_apk="$td/zan-test.apk"
  printf 'FAKE-KEYSTORE' > "$fake_ks"
  printf 'FAKE-APK' > "$fake_apk"
  local secret_store_pass="SUPER_SECRET_STORE_PASS_98765"
  local secret_key_pass="SUPER_SECRET_KEY_PASS_54321"
  local rc out=""

  # 1. --android-release missing any keystore env var -> exit 2 naming the missing var (never falls back, never leaks secrets)
  local missing_var
  for missing_var in \
    ZAN_ANDROID_KEYSTORE_PATH \
    ZAN_ANDROID_KEYSTORE_PASSWORD \
    ZAN_ANDROID_KEY_ALIAS \
    ZAN_ANDROID_KEY_PASSWORD; do
    rc=0
    set +e
    out="$(
      ZAN_ANDROID_KEYSTORE_PATH="$fake_ks" \
      ZAN_ANDROID_KEYSTORE_PASSWORD="$secret_store_pass" \
      ZAN_ANDROID_KEY_ALIAS="zan-release" \
      ZAN_ANDROID_KEY_PASSWORD="$secret_key_pass" \
      env -u "$missing_var" bash "$0" --android-release 2>&1
    )"
    rc=$?
    set -e
    if [ "$rc" -ne 2 ]; then
      echo "ERROR: expected exit 2 for --android-release missing $missing_var, got rc=$rc ($out)" >&2
      exit 1
    fi
    if [[ "$out" != *"$missing_var"* ]]; then
      echo "ERROR: --android-release missing $missing_var did not name variable in output: $out" >&2
      exit 1
    fi
    if [[ "$out" == *"$secret_store_pass"* ]] || [[ "$out" == *"$secret_key_pass"* ]]; then
      echo "ERROR: --android-release leaked secret password into output" >&2
      exit 1
    fi
  done

  # Also check whitespace-only password is rejected with exit 2 and zero secret leak
  rc=0
  set +e
  out="$(
    ZAN_ANDROID_KEYSTORE_PATH="$fake_ks" \
    ZAN_ANDROID_KEYSTORE_PASSWORD="   " \
    ZAN_ANDROID_KEY_ALIAS="zan-release" \
    ZAN_ANDROID_KEY_PASSWORD="$secret_key_pass" \
    bash "$0" --android-release 2>&1
  )"
  rc=$?
  set -e
  if [ "$rc" -ne 2 ] || [[ "$out" != *"ZAN_ANDROID_KEYSTORE_PASSWORD"* ]] || [[ "$out" == *"$secret_key_pass"* ]]; then
    echo "ERROR: whitespace-only ZAN_ANDROID_KEYSTORE_PASSWORD check failed (rc=$rc)" >&2
    exit 1
  fi

  # 2. --android-release mutual exclusions and --serial / --install flag rules -> exit 2
  local bad_args
  for bad_args in \
    "--android-release --check-only" \
    "--android-release --self-test" \
    "--android-release --ios-device --unsigned" \
    "--android-release --ios-sim" \
    "--android-release --android-apk" \
    "--android-apk --serial emulator-5554" \
    "--android-release --serial emulator-5554" \
    "--ios-device --unsigned --serial emulator-5554" \
    "--print-android-sha1 --check-only"; do
    rc=0
    # shellcheck disable=SC2086
    ZAN_ANDROID_KEYSTORE_PATH="$fake_ks" \
    ZAN_ANDROID_KEYSTORE_PASSWORD="$secret_store_pass" \
    ZAN_ANDROID_KEY_ALIAS="zan-release" \
    ZAN_ANDROID_KEY_PASSWORD="$secret_key_pass" \
    ZAN_IOS_BUNDLE_ID="" \
    bash "$0" $bad_args >/dev/null 2>&1 || rc=$?
    if [ "$rc" -ne 2 ]; then
      echo "ERROR: expected exit 2 for 'build-mobile-hosts.sh $bad_args', got rc=$rc" >&2
      exit 1
    fi
  done
  rc=0
  ZAN_IOS_BUNDLE_ID="" bash "$0" --android-apk --install --serial "" >/dev/null 2>&1 || rc=$?
  if [ "$rc" -ne 2 ]; then
    echo "ERROR: expected exit 2 for empty --serial '', got rc=$rc" >&2
    exit 1
  fi

  # 3. Mock adb: verify --android-apk --install --serial <id> args and error propagation
  local adb_log="$td/adb.log"
  cat > "$td/bin/adb" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' "$*" > "$MOCK_ADB_LOG"
exit "${MOCK_ADB_EXIT:-0}"
EOF
  chmod +x "$td/bin/adb"

  (
    export PATH="$td/bin:$PATH"
    export MOCK_ADB_LOG="$adb_log"
    export MOCK_ADB_EXIT=0
    install_android_apk "$fake_apk" "emulator-5554" >/dev/null
  )
  local recorded_adb
  recorded_adb="$(cat "$adb_log")"
  if [ "$recorded_adb" != "-s emulator-5554 install -r $fake_apk" ]; then
    echo "ERROR: mock adb with --serial got unexpected args: '$recorded_adb'" >&2
    exit 1
  fi

  (
    export PATH="$td/bin:$PATH"
    export MOCK_ADB_LOG="$adb_log"
    export MOCK_ADB_EXIT=0
    install_android_apk "$fake_apk" "" >/dev/null
  )
  recorded_adb="$(cat "$adb_log")"
  if [ "$recorded_adb" != "install -r $fake_apk" ]; then
    echo "ERROR: mock adb without --serial got unexpected args: '$recorded_adb'" >&2
    exit 1
  fi

  rc=0
  (
    export PATH="$td/bin:$PATH"
    export MOCK_ADB_LOG="$adb_log"
    export MOCK_ADB_EXIT=7
    install_android_apk "$fake_apk" "emulator-5554" >/dev/null 2>&1
  ) || rc=$?
  if [ "$rc" -ne 7 ]; then
    echo "ERROR: install_android_apk did not propagate adb exit code 7 (got rc=$rc)" >&2
    exit 1
  fi

  # 4. Mock apksigner & mock keytool: verify SHA-1 extraction, failure propagation, atomic publish, and zero secret leak
  cat > "$td/bin/apksigner" <<'EOF'
#!/usr/bin/env bash
if [ "${MOCK_APKSIGNER_FAIL:-0}" = "1" ]; then
  echo "DOES NOT VERIFY" >&2
  exit 1
fi
if [ "${MOCK_APKSIGNER_NO_SHA1:-0}" = "1" ]; then
  echo "Verified using v2 scheme"
  exit 0
fi
if [ "${MOCK_APKSIGNER_PUBKEY_ONLY:-0}" = "1" ]; then
  echo "Signer #1 public key SHA-1 digest: a1b2c3d4e5f60718293a4b5c6d7e8f9012345678"
  exit 0
fi
if [ "${MOCK_APKSIGNER_41_HEX:-0}" = "1" ]; then
  echo "Signer #1 certificate SHA-1 digest: a1b2c3d4e5f60718293a4b5c6d7e8f90123456789"
  exit 0
fi
echo "Signer #1 certificate DN: CN=Zan Test"
echo "Signer #1 certificate SHA-1 digest: a1b2c3d4e5f60718293a4b5c6d7e8f9012345678"
EOF
  chmod +x "$td/bin/apksigner"

  cat > "$td/bin/keytool" <<'EOF'
#!/usr/bin/env bash
for arg in "$@"; do
  if [[ "$arg" == *"SUPER_SECRET_"* ]]; then
    echo "ERROR: secret password leaked onto keytool command line!" >&2
    exit 99
  fi
done
if [ "${MOCK_KEYTOOL_UNSIGNED_ZIP:-0}" = "1" ]; then
  echo "Not a signed jar file"
  exit 0
fi
if [ "${MOCK_KEYTOOL_REQUIRE_ENV:-0}" = "1" ]; then
  if [[ "$*" != *"-storepass:env ZAN_ANDROID_KEYSTORE_PASSWORD"* ]]; then
    echo "ERROR: keytool must pass password via -storepass:env ZAN_ANDROID_KEYSTORE_PASSWORD" >&2
    exit 98
  fi
fi
echo "Alias name: zan-release"
echo "Certificate fingerprints:"
echo "         SHA1: 11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44"
EOF
  chmod +x "$td/bin/keytool"

  # P1-1: Release verification requires apksigner + valid SHA-1, and atomic publish preserves prior APK on failure
  local pub_dir="$td/publish"
  mkdir -p "$pub_dir"
  local final_rel_apk="$pub_dir/zan-mobile-release.apk"
  printf 'PREVIOUS-VERIFIED-APK' > "$final_rel_apk"

  # Missing apksigner in release mode -> MUST fail even when keytool is present, and MUST NOT overwrite final_rel_apk
  local no_apksigner_bin="$td/bin-no-apksigner"
  mkdir -p "$no_apksigner_bin"
  cp "$td/bin/keytool" "$no_apksigner_bin/keytool"
  rc=0
  (
    export PATH="$no_apksigner_bin:/usr/bin:/bin"
    export ANDROID_HOME="$td/empty-sdk"
    export ANDROID_SDK_ROOT="$td/empty-sdk"
    export HOME="$td/empty-home"
    publish_verified_android_apk "$fake_apk" "$final_rel_apk" "release" "" 1 >/dev/null 2>&1
  ) || rc=$?
  if [ "$rc" -eq 0 ] || [ "$(cat "$final_rel_apk")" != "PREVIOUS-VERIFIED-APK" ]; then
    echo "ERROR: release publish without apksigner must fail and preserve previous APK (rc=$rc)" >&2
    exit 1
  fi

  # Failing apksigner in release mode -> MUST fail and preserve final_rel_apk
  rc=0
  PATH="$td/bin:$PATH" MOCK_APKSIGNER_FAIL=1 publish_verified_android_apk "$fake_apk" "$final_rel_apk" "release" "" 1 >/dev/null 2>&1 || rc=$?
  if [ "$rc" -eq 0 ] || [ "$(cat "$final_rel_apk")" != "PREVIOUS-VERIFIED-APK" ]; then
    echo "ERROR: release publish with failing apksigner must fail and preserve previous APK (rc=$rc)" >&2
    exit 1
  fi

  # apksigner returning 0 without SHA-1 digest in release mode -> MUST fail and preserve final_rel_apk
  rc=0
  PATH="$td/bin:$PATH" MOCK_APKSIGNER_NO_SHA1=1 publish_verified_android_apk "$fake_apk" "$final_rel_apk" "release" "" 1 >/dev/null 2>&1 || rc=$?
  if [ "$rc" -eq 0 ] || [ "$(cat "$final_rel_apk")" != "PREVIOUS-VERIFIED-APK" ]; then
    echo "ERROR: release publish with missing SHA-1 must fail and preserve previous APK (rc=$rc)" >&2
    exit 1
  fi

  # Unsigned ZIP where keytool exits 0 with "Not a signed jar file" -> MUST fail when require_sha1=1
  rc=0
  (
    export PATH="$no_apksigner_bin:/usr/bin:/bin"
    export ANDROID_HOME="$td/empty-sdk"
    export ANDROID_SDK_ROOT="$td/empty-sdk"
    export HOME="$td/empty-home"
    export JAVA_HOME=""
    MOCK_KEYTOOL_UNSIGNED_ZIP=1 verify_and_print_android_apk_signature "$fake_apk" "debug" "" 1 >/dev/null 2>&1
  ) || rc=$?
  if [ "$rc" -eq 0 ]; then
    echo "ERROR: unsigned ZIP with keytool rc=0 ('Not a signed jar file') was not rejected when SHA-1 is required" >&2
    exit 1
  fi

  # R3 P1: Command-substitution publish_verified_android_apk handles cp & mv failure cleanly (0 staging residue, old APK untouched)
  local dbg_apk="$pub_dir/zan-mobile-debug.apk"
  printf 'PREVIOUS-DEBUG-APK' > "$dbg_apk"
  rc=0
  set +e
  out="$(
    export PATH="$no_apksigner_bin:/usr/bin:/bin"
    export ANDROID_HOME="$td/empty-sdk"
    export ANDROID_SDK_ROOT="$td/empty-sdk"
    export HOME="$td/empty-home"
    sig_summary="$(publish_verified_android_apk "$td/missing-src.apk" "$dbg_apk" "debug" "" 0 2>&1)"
  )"
  rc=$?
  set -e
  if [ "$rc" -eq 0 ] || [ "$(cat "$dbg_apk")" != "PREVIOUS-DEBUG-APK" ] || [ -n "$(find "$pub_dir" -name '*.staging.*' 2>/dev/null)" ]; then
    echo "ERROR: publish_verified_android_apk cp failure did not fail cleanly or left staging residue (rc=$rc)" >&2
    exit 1
  fi

  local fail_mv_bin="$td/bin-fail-mv"
  mkdir -p "$fail_mv_bin"
  cp "$td/bin/apksigner" "$fail_mv_bin/apksigner"
  printf '#!/usr/bin/env bash\nexit 13\n' > "$fail_mv_bin/mv"
  chmod +x "$fail_mv_bin/mv"
  rc=0
  set +e
  out="$(
    export PATH="$fail_mv_bin:/usr/bin:/bin"
    sig_summary="$(publish_verified_android_apk "$fake_apk" "$final_rel_apk" "release" "" 1 2>&1)"
  )"
  rc=$?
  set -e
  if [ "$rc" -ne 13 ] || [ "$(cat "$final_rel_apk")" != "PREVIOUS-VERIFIED-APK" ] || [ -n "$(find "$pub_dir" -name '*.staging.*' 2>/dev/null)" ]; then
    echo "ERROR: publish_verified_android_apk mv failure did not return 13, preserve old APK, or clean staging (rc=$rc)" >&2
    exit 1
  fi

  # R3 P2-1: Reject public-key-only SHA-1 and 41-char hex certificate SHA-1 (no publish, no adb)
  rm -f "$adb_log"
  local bad_sig_env
  for bad_sig_env in MOCK_APKSIGNER_PUBKEY_ONLY MOCK_APKSIGNER_41_HEX; do
    rc=0
    set +e
    (
      export PATH="$td/bin:$PATH"
      export MOCK_ADB_LOG="$adb_log"
      export "$bad_sig_env=1"
      sig_summary="$(publish_verified_android_apk "$fake_apk" "$final_rel_apk" "release" "" 1 2>&1)" || exit $?
      install_android_apk "$final_rel_apk" "emulator-5554"
    ) >/dev/null 2>&1
    rc=$?
    set -e
    if [ "$rc" -eq 0 ] || [ "$(cat "$final_rel_apk")" != "PREVIOUS-VERIFIED-APK" ] || [ -e "$adb_log" ]; then
      echo "ERROR: $bad_sig_env was not rejected cleanly before publish/adb (rc=$rc)" >&2
      exit 1
    fi
  done
  if printf '         SHA1: 11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55\n' | extract_sha1_fingerprint keytool >/dev/null 2>&1; then
    echo "ERROR: extract_sha1_fingerprint keytool unexpectedly accepted 21-byte fingerprint" >&2
    exit 1
  fi

  # Valid apksigner in release mode -> atomically publishes new APK and prints normalized SHA-1
  out="$(PATH="$td/bin:$PATH" publish_verified_android_apk "$fake_apk" "$final_rel_apk" "release" "" 1 2>&1)"
  if [[ "$out" != *"A1:B2:C3:D4:E5:F6:07:18:29:3A:4B:5C:6D:7E:8F:90:12:34:56:78"* ]] || [[ "$out" != *"signing_verified: yes (apksigner)"* ]] || [ "$(cat "$final_rel_apk")" != "FAKE-APK" ]; then
    echo "ERROR: valid release publish/verification failed (out=$out)" >&2
    exit 1
  fi

  # Standalone --print-android-sha1 with mock keytool via env password (no leak to argv or output)
  set +e
  out="$(
    PATH="$td/bin:$PATH" \
    JAVA_HOME="" \
    MOCK_KEYTOOL_REQUIRE_ENV=1 \
    ZAN_ANDROID_KEYSTORE_PATH="$fake_ks" \
    ZAN_ANDROID_KEYSTORE_PASSWORD="$secret_store_pass" \
    ZAN_ANDROID_KEY_ALIAS="zan-release" \
    ZAN_ANDROID_KEY_PASSWORD="$secret_key_pass" \
    bash "$0" --print-android-sha1 2>&1
  )"
  rc=$?
  set -e
  if [ "$rc" -ne 0 ] || [[ "$out" != *"11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44"* ]]; then
    echo "ERROR: --print-android-sha1 keystore test failed (rc=$rc, out=$out)" >&2
    exit 1
  fi
  if [[ "$out" == *"$secret_store_pass"* ]] || [[ "$out" == *"$secret_key_pass"* ]]; then
    echo "ERROR: --print-android-sha1 leaked secret password into output" >&2
    exit 1
  fi

  # P1-2: bash -x xtrace MUST NOT leak signing passwords in --android-release or --print-android-sha1
  set +e
  out="$(
    ZAN_ANDROID_KEYSTORE_PATH="$fake_ks" \
    ZAN_ANDROID_KEYSTORE_PASSWORD="$secret_store_pass" \
    ZAN_ANDROID_KEY_ALIAS="zan-release" \
    ZAN_ANDROID_KEY_PASSWORD="" \
    bash -x "$0" --android-release 2>&1
  )"
  rc=$?
  set -e
  if [ "$rc" -ne 2 ] || [[ "$out" == *"$secret_store_pass"* ]]; then
    echo "ERROR: bash -x --android-release leaked password or wrong rc ($rc)" >&2
    exit 1
  fi

  set +e
  out="$(
    PATH="$td/bin:$PATH" \
    JAVA_HOME="" \
    MOCK_KEYTOOL_REQUIRE_ENV=1 \
    ZAN_ANDROID_KEYSTORE_PATH="$fake_ks" \
    ZAN_ANDROID_KEYSTORE_PASSWORD="$secret_store_pass" \
    ZAN_ANDROID_KEY_ALIAS="zan-release" \
    ZAN_ANDROID_KEY_PASSWORD="$secret_key_pass" \
    bash -x "$0" --print-android-sha1 2>&1
  )"
  rc=$?
  set -e
  if [ "$rc" -ne 0 ] || [[ "$out" == *"$secret_store_pass"* ]] || [[ "$out" == *"$secret_key_pass"* ]]; then
    echo "ERROR: bash -x --print-android-sha1 leaked password or failed (rc=$rc)" >&2
    exit 1
  fi

  # P2-1: Nonexistent keystore path -> exit 2 immediately; relative path resolves to canonical absolute path
  rc=0
  ZAN_ANDROID_KEYSTORE_PATH="$td/does-not-exist.jks" \
  ZAN_ANDROID_KEYSTORE_PASSWORD="$secret_store_pass" \
  ZAN_ANDROID_KEY_ALIAS="zan-release" \
  ZAN_ANDROID_KEY_PASSWORD="$secret_key_pass" \
  bash "$0" --android-release >/dev/null 2>&1 || rc=$?
  if [ "$rc" -ne 2 ]; then
    echo "ERROR: expected exit 2 for nonexistent ZAN_ANDROID_KEYSTORE_PATH, got rc=$rc" >&2
    exit 1
  fi

  local resolved_ks
  resolved_ks="$(
    cd "$td"
    export ZAN_ANDROID_KEYSTORE_PATH="./release.jks"
    export ZAN_ANDROID_KEYSTORE_PASSWORD="$secret_store_pass"
    export ZAN_ANDROID_KEY_ALIAS="zan-release"
    export ZAN_ANDROID_KEY_PASSWORD="$secret_key_pass"
    validate_android_release_env
    printf '%s' "$ZAN_ANDROID_KEYSTORE_PATH"
  )"
  if [[ "$resolved_ks" != /* ]] || [ "$resolved_ks" != "$(resolve_canonical_file_path "$fake_ks")" ]; then
    echo "ERROR: relative ZAN_ANDROID_KEYSTORE_PATH was not canonicalized: '$resolved_ks'" >&2
    exit 1
  fi

  # P2-2: Multiple release APK candidates -> fail non-zero and list candidates (never silently pick first)
  local multi_dir="$td/multi-release"
  mkdir -p "$multi_dir"
  printf 'A' > "$multi_dir/app-release-a.apk"
  printf 'B' > "$multi_dir/app-release-b.apk"
  rc=0
  set +e
  out="$(select_single_android_apk "$multi_dir" "release" 2>&1)"
  rc=$?
  set -e
  if [ "$rc" -eq 0 ] || [[ "$out" != *"app-release-a.apk"* ]] || [[ "$out" != *"app-release-b.apk"* ]]; then
    echo "ERROR: select_single_android_apk did not reject multiple release APK candidates (rc=$rc, out=$out)" >&2
    exit 1
  fi

  # R3 P2-2: Single release APK with embedded newline in filename succeeds via find -print0
  local nl_dir="$td/nl-release"
  mkdir -p "$nl_dir"
  local nl_apk="$nl_dir/app"$'\n'"release.apk"
  printf 'NL' > "$nl_apk"
  out="$(select_single_android_apk "$nl_dir" "release")"
  if [ "$out" != "$nl_apk" ]; then
    echo "ERROR: select_single_android_apk failed on filename containing newline" >&2
    exit 1
  fi

  # P2-3: Value-taking option followed by another option (e.g. --serial --print-android-sha1) -> exit 2;
  # iOS-only + --print-android-sha1 -> exit 2
  for bad_args in \
    "--android-apk --install --serial --print-android-sha1" \
    "--ios-device --profile --install" \
    "--ios-sim --print-android-sha1" \
    "--ios-device --unsigned --print-android-sha1"; do
    rc=0
    # shellcheck disable=SC2086
    ZAN_IOS_BUNDLE_ID="" bash "$0" $bad_args >/dev/null 2>&1 || rc=$?
    if [ "$rc" -ne 2 ]; then
      echo "ERROR: expected exit 2 for 'build-mobile-hosts.sh $bad_args', got rc=$rc" >&2
      exit 1
    fi
  done

  # 5. iOS --ios-device OAuth/Scheme preflight: mismatch -> exit 2, standalone reversed scheme -> exit 2, match -> exit 0, unset -> exit 0
  rc=0
  set +e
  out="$(
    ZAN_IOS_BUNDLE_ID="" \
    ZAN_IOS_OAUTH_CLIENT_ID="12345-abc.apps.googleusercontent.com" \
    ZAN_IOS_OAUTH_REVERSED_SCHEME="com.googleusercontent.apps.99999-wrong" \
    bash "$0" --ios-device --unsigned 2>&1
  )"
  rc=$?
  set -e
  if [ "$rc" -ne 2 ] || [[ "$out" != *"does not match"* ]]; then
    echo "ERROR: expected exit 2 on mismatched --ios-device OAuth client ID & reversed scheme, got rc=$rc ($out)" >&2
    exit 1
  fi

  # P2-4: Standalone ZAN_IOS_OAUTH_REVERSED_SCHEME without ZAN_IOS_OAUTH_CLIENT_ID -> exit 2
  rc=0
  set +e
  out="$(
    ZAN_IOS_BUNDLE_ID="" \
    ZAN_IOS_OAUTH_CLIENT_ID="" \
    ZAN_IOS_OAUTH_REVERSED_SCHEME="com.googleusercontent.apps.12345-abc" \
    bash "$0" --ios-device --unsigned 2>&1
  )"
  rc=$?
  set -e
  if [ "$rc" -ne 2 ] || [[ "$out" != *"ZAN_IOS_OAUTH_CLIENT_ID"* ]]; then
    echo "ERROR: expected exit 2 on standalone ZAN_IOS_OAUTH_REVERSED_SCHEME without client ID, got rc=$rc ($out)" >&2
    exit 1
  fi

  rc=0
  set +e
  out="$(
    ZAN_IOS_BUNDLE_ID="" \
    ZAN_IOS_OAUTH_CLIENT_ID="not_valid_client_id" \
    ZAN_IOS_OAUTH_REVERSED_SCHEME="" \
    bash "$0" --ios-device --unsigned 2>&1
  )"
  rc=$?
  set -e
  if [ "$rc" -ne 2 ]; then
    echo "ERROR: expected exit 2 on malformed --ios-device ZAN_IOS_OAUTH_CLIENT_ID, got rc=$rc ($out)" >&2
    exit 1
  fi

  # Matching OAuth client ID + reversed scheme passes preflight
  (
    ZAN_IOS_OAUTH_CLIENT_ID="12345-abc.apps.googleusercontent.com" \
    ZAN_IOS_OAUTH_REVERSED_SCHEME="com.googleusercontent.apps.12345-abc" \
    validate_ios_device_oauth_preflight
  ) || { echo "ERROR: matching iOS OAuth client ID and reversed scheme failed preflight" >&2; exit 1; }

  # Unset OAuth env vars preserve existing behavior (pass with exit 0)
  (
    ZAN_IOS_OAUTH_CLIENT_ID="" \
    ZAN_IOS_OAUTH_REVERSED_SCHEME="" \
    validate_ios_device_oauth_preflight
  ) || { echo "ERROR: empty iOS OAuth env vars failed preflight" >&2; exit 1; }

  # Verify Info.plist OAuth scheme injection + cross-URLType idempotent dedupe
  local test_plist="$td/Info.plist"
  cp "$PKG_DIR/ios/Info.plist" "$test_plist"
  inject_and_verify_ios_info_plist_oauth_scheme "$test_plist" "surf.afk.zan" "com.googleusercontent.apps.12345-abc"

  local multi_urltype_plist="$td/Info-multi.plist"
  cp "$PKG_DIR/ios/Info.plist" "$multi_urltype_plist"
  python3 - "$multi_urltype_plist" <<'PY'
import pathlib, plistlib, sys
p = pathlib.Path(sys.argv[1])
with p.open("rb") as f:
    data = plistlib.load(f)
data["CFBundleURLTypes"].append({
    "CFBundleURLName": "surf.afk.zan.oauth",
    "CFBundleURLSchemes": ["com.googleusercontent.apps.12345-abc"],
})
with p.open("wb") as f:
    plistlib.dump(data, f, fmt=plistlib.FMT_XML)
PY
  inject_and_verify_ios_info_plist_oauth_scheme "$multi_urltype_plist" "surf.afk.zan" "com.googleusercontent.apps.12345-abc"
  python3 - "$multi_urltype_plist" <<'PY'
import pathlib, plistlib, sys
with pathlib.Path(sys.argv[1]).open("rb") as f:
    data = plistlib.load(f)
first_schemes = data["CFBundleURLTypes"][0]["CFBundleURLSchemes"]
if "com.googleusercontent.apps.12345-abc" in first_schemes:
    raise SystemExit(f"ERROR: scheme was duplicated into CFBundleURLTypes[0]: {first_schemes!r}")
PY

  rm -rf "$td"
  echo "OK: Android self-install (--android-release/--serial/--print-android-sha1) & iOS --ios-device OAuth preflight self-tests passed"
}

validate_out_dir() {
  local d="$1"
  local trimmed="${d#"${d%%[![:space:]]*}"}"
  trimmed="${trimmed%"${trimmed##*[![:space:]]}"}"
  if [ -z "$trimmed" ]; then
    echo "ERROR: --out-dir must be non-empty" >&2
    exit 2
  fi
  local stripped="${trimmed%/}"
  if [ -z "$stripped" ]; then
    echo "ERROR: refusing dangerous --out-dir '$d'" >&2
    exit 2
  fi
}

validate_rfc3986_scheme() {
  local scheme="$1"
  if [[ ! "$scheme" =~ ^[A-Za-z][A-Za-z0-9+.-]*$ ]]; then
    echo "ERROR: invalid RFC 3986 URL scheme '$scheme' (must match ^[A-Za-z][A-Za-z0-9+.-]*$)" >&2
    return 1
  fi
}

validate_android_app_id() {
  local app_id="$1"
  if [[ ! "$app_id" =~ ^[a-zA-Z][a-zA-Z0-9_]*(\.[a-zA-Z][a-zA-Z0-9_]*)+$ ]]; then
    echo "ERROR: invalid Android applicationId '$app_id'" >&2
    return 1
  fi
}

file_size_bytes() {
  wc -c < "$1" | tr -d '[:space:]'
}

require_opt_value() {
  local opt="$1"
  local argc="$2"
  local val="${3:-}"
  if [ "$argc" -le 0 ] || [[ -z "${val//[[:space:]]/}" ]] || [[ "$val" == -* ]]; then
    echo "ERROR: $opt requires a value (got '${val:-<missing>}')" >&2
    exit 2
  fi
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --check-only|--self-test) DO_CHECK=1 ;;
    --ios-sim) DO_IOS_SIM=1 ;;
    --ios-device) DO_IOS_DEVICE=1 ;;
    --unsigned) IOS_UNSIGNED=1 ;;
    --install) DO_INSTALL=1 ;;
    --device)
      shift
      require_opt_value "--device" "$#" "${1:-}"
      IOS_DEVICE_ID="$1"
      IOS_DEVICE_EXPLICIT=1
      ;;
    --sign-identity)
      shift
      require_opt_value "--sign-identity" "$#" "${1:-}"
      IOS_SIGN_IDENTITY="$1"
      ;;
    --profile)
      shift
      require_opt_value "--profile" "$#" "${1:-}"
      IOS_PROFILE="$1"
      ;;
    --bundle-id)
      shift
      require_opt_value "--bundle-id" "$#" "${1:-}"
      IOS_BUNDLE_ID="$1"
      IOS_BUNDLE_ID_EXPLICIT=1
      ;;
    --team-id)
      shift
      require_opt_value "--team-id" "$#" "${1:-}"
      IOS_TEAM_ID="$1"
      ;;
    --ios-version)
      shift
      require_opt_value "--ios-version" "$#" "${1:-}"
      IOS_VERSION="$1"
      ;;
    --ios-build)
      shift
      require_opt_value "--ios-build" "$#" "${1:-}"
      IOS_BUILD="$1"
      ;;
    --ios-signing-mode)
      shift
      require_opt_value "--ios-signing-mode" "$#" "${1:-}"
      IOS_SIGNING_MODE="$1"
      IOS_SIGNING_MODE_EXPLICIT=1
      ;;
    --android-apk) DO_ANDROID_APK=1 ;;
    --android-release) DO_ANDROID_RELEASE=1 ;;
    --print-android-sha1) DO_PRINT_ANDROID_SHA1=1 ;;
    --serial)
      shift
      require_opt_value "--serial" "$#" "${1:-}"
      ANDROID_SERIAL_ARG="$1"
      ANDROID_SERIAL_EXPLICIT=1
      ;;
    --out-dir|--out)
      OPT_NAME="$1"
      shift
      require_opt_value "$OPT_NAME" "$#" "${1:-}"
      OUT_DIR="$1"
      ;;
    -h|--help) usage; exit 0 ;;
    *) echo "ERROR: unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

if [ "$DO_CHECK" -eq 0 ] && [ "$DO_IOS_SIM" -eq 0 ] && [ "$DO_IOS_DEVICE" -eq 0 ] && [ "$DO_ANDROID_APK" -eq 0 ] && [ "$DO_ANDROID_RELEASE" -eq 0 ] && [ "$DO_PRINT_ANDROID_SHA1" -eq 0 ]; then
  usage >&2
  exit 2
fi

validate_out_dir "$OUT_DIR"
validate_ios_device_flags

# Load pinned revisions from mobile/deps.env (SSOT)
DEPS_ENV="$MOBILE_DIR/deps.env"
[ -f "$DEPS_ENV" ] || { echo "ERROR: missing $DEPS_ENV" >&2; exit 1; }
# shellcheck source=/dev/null
source "$DEPS_ENV"

resolve_pionc_bin() {
  local rev10="${PION_REV:0:10}"
  if [ -n "${PIONC:-}" ]; then
    echo "$PIONC"
  elif [ -x "$HOME/.cache/shelf/pion-${rev10}-prebuilt/out/pionc2" ]; then
    echo "$HOME/.cache/shelf/pion-${rev10}-prebuilt/out/pionc2"
  elif [ -x "$HOME/.cache/pion-ui-toolchain/${PION_REV}/bin/pionc" ]; then
    echo "$HOME/.cache/pion-ui-toolchain/${PION_REV}/bin/pionc"
  elif command -v pionc >/dev/null 2>&1; then
    command -v pionc
  else
    echo ""
  fi
}

run_check_only() {
  echo "[check-only] validating shell syntax, deps.env pins, iOS plists, and Android Gradle templates..."
  bash -n "$0"

  # Built-in negative check: ensure RFC 3986 scheme validator rejects underscores.
  if validate_rfc3986_scheme "com.googleusercontent.apps.ZAN_IOS_OAUTH_CLIENT_PREFIX" 2>/dev/null; then
    echo "ERROR: RFC 3986 scheme validator unexpectedly accepted underscore placeholder" >&2
    exit 1
  fi
  if [ -n "${ZAN_IOS_OAUTH_REVERSED_SCHEME:-}" ]; then
    validate_rfc3986_scheme "$ZAN_IOS_OAUTH_REVERSED_SCHEME"
  fi
  run_oauth_stage_py resolve-ios-scheme \
    "${ZAN_IOS_OAUTH_CLIENT_ID:-}" \
    "${ZAN_IOS_OAUTH_REVERSED_SCHEME:-}" \
    "${ZAN_ANDROID_OAUTH_CLIENT_ID:-}" >/dev/null
  run_oauth_stage_py self-test "$HOST_ENTRY_DIR"
  test_prepare_host_entry_dir_fail_closed
  test_ios_device_shell_paths
  test_ios_device_cli_validation
  test_android_self_install_and_ios_oauth_preflight
  test_xcode_developer_dir_and_info_plist_contract
  validate_android_app_id "${ZAN_ANDROID_APP_ID:-surf.afk.zan}"
  validate_ios_info_plist_file "$PKG_DIR/ios/Info.plist"

  python3 - "$MOBILE_DIR" "$PION_REV" "$INVAR_REV" "$INVAR_UI_REV" <<'PY'
import pathlib
import plistlib
import re
import sys
import xml.etree.ElementTree as ET

mobile_dir = pathlib.Path(sys.argv[1])
pion_rev, invar_rev, invar_ui_rev = sys.argv[2], sys.argv[3], sys.argv[4]
pkg_dir = mobile_dir / "packaging"

hex40 = re.compile(r"^[0-9a-f]{40}$")
rfc3986_scheme = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*$")

for name, val in [("PION_REV", pion_rev), ("INVAR_REV", invar_rev), ("INVAR_UI_REV", invar_ui_rev)]:
    if not hex40.match(val):
        raise SystemExit(f"ERROR: mobile/deps.env {name} is not a 40-char SHA: {val!r}")

def parse_toml_deps(text: str, section: str) -> dict[str, tuple[dict[str, object], str]]:
    """Minimal strict parser for inline table entries in a single pion.toml table."""
    deps: dict[str, tuple[dict[str, object], str]] = {}
    in_deps = False
    for raw_line in text.splitlines():
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        if line.startswith("["):
            in_deps = line == section
            continue
        if not in_deps:
            continue
        m = re.match(r'^([A-Za-z0-9_-]+)\s*=\s*\{(.*)\}\s*$', line)
        if not m:
            continue
        key, body = m.group(1), m.group(2)
        fields: dict[str, object] = {}
        for k, s_val, b_val in re.findall(r'([A-Za-z0-9_-]+)\s*=\s*(?:"([^"]*)"|(true|false))', body):
            fields[k] = s_val if b_val == "" else (b_val == "true")
        deps[key] = (fields, body)
    return deps

# 1. Strict drift check across host_entry/pion.toml, mobile/pion.toml, and mobile/pion.lock
host_toml_text = (pkg_dir / "host_entry" / "pion.toml").read_text(encoding="utf-8")
host_deps = parse_toml_deps(host_toml_text, "[dependencies]")
thread_pair = host_deps.get("thread")
if not thread_pair:
    raise SystemExit("ERROR: host_entry/pion.toml missing 'thread = { std = true }'")
thread_entry, thread_raw = thread_pair
if (
    thread_entry != {"std": True}
    or type(thread_entry.get("std")) is not bool
    or not re.fullmatch(r"\s*std\s*=\s*true\s*", thread_raw)
):
    raise SystemExit(
        f"ERROR: host_entry/pion.toml 'thread' must be exactly '{{ std = true }}', got '{{{thread_raw}}}'"
    )
for dep_name in ("mobile_core", "mobile_worker", "zan_mobile_app"):
    pair = host_deps.get(dep_name)
    if not pair:
        raise SystemExit(f"ERROR: host_entry/pion.toml missing dependency '{dep_name}'")
    entry, _ = pair
    expected_path = f"../../packages/{dep_name}"
    if entry.get("path") != expected_path:
        raise SystemExit(f"ERROR: host_entry/pion.toml '{dep_name}' path {entry.get('path')!r} != {expected_path!r}")
for dep_name in ("host", "hostapi", "ui", "view"):
    pair = host_deps.get(dep_name)
    if not pair:
        raise SystemExit(f"ERROR: host_entry/pion.toml missing dependency '{dep_name}'")
    entry, _ = pair
    if entry.get("git") != "https://github.com/AFK-surf/invar.git":
        raise SystemExit(f"ERROR: host_entry/pion.toml '{dep_name}' git URL mismatch: {entry.get('git')!r}")
    if entry.get("rev") != invar_rev:
        raise SystemExit(f"ERROR: host_entry/pion.toml '{dep_name}' rev {entry.get('rev')!r} != INVAR_REV {invar_rev!r}")
    if entry.get("subdir") != f"packages/{dep_name}":
        raise SystemExit(f"ERROR: host_entry/pion.toml '{dep_name}' subdir mismatch: {entry.get('subdir')!r}")

for forbidden_flag in ("INVAR_IOS_MIC", "INVAR_IOS_CAMERA", "INVAR_IOS_PHOTOS"):
    if forbidden_flag in host_toml_text:
        raise SystemExit(f"ERROR: host_entry/pion.toml must not enable {forbidden_flag} by default")

ws_toml_deps = parse_toml_deps((mobile_dir / "pion.toml").read_text(encoding="utf-8"), "[workspace.dependencies]")
invar_ws_count = 0
invar_ui_ws_count = 0
for dep_name, (entry, _) in ws_toml_deps.items():
    git_url = entry.get("git", "")
    if git_url == "https://github.com/AFK-surf/invar.git":
        invar_ws_count += 1
        if entry.get("rev") != invar_rev:
            raise SystemExit(f"ERROR: mobile/pion.toml '{dep_name}' rev {entry.get('rev')!r} != INVAR_REV {invar_rev!r}")
    elif git_url == "https://github.com/AFK-surf/invar-ui.git":
        invar_ui_ws_count += 1
        if entry.get("rev") != invar_ui_rev:
            raise SystemExit(f"ERROR: mobile/pion.toml '{dep_name}' rev {entry.get('rev')!r} != INVAR_UI_REV {invar_ui_rev!r}")
if invar_ws_count == 0 or invar_ui_ws_count == 0:
    raise SystemExit("ERROR: mobile/pion.toml missing expected invar or invar-ui workspace dependencies")

lock_text = (mobile_dir / "pion.lock").read_text(encoding="utf-8")
for repo_url, expected_rev, label in (
    ("https://github.com/AFK-surf/invar.git", invar_rev, "INVAR_REV"),
    ("https://github.com/AFK-surf/invar-ui.git", invar_ui_rev, "INVAR_UI_REV"),
):
    revs = set(re.findall(
        rf'git\s*=\s*"{re.escape(repo_url)}"[^\n]*\n(?:[^\[]*?\n)?rev\s*=\s*"([0-9a-f]{{40}})"',
        lock_text,
    ))
    if not revs:
        # Also handle single-line or reversed key order inside [[package]] blocks
        for block in lock_text.split("[["):
            if repo_url in block:
                m = re.search(r'rev\s*=\s*"([0-9a-f]{40})"', block)
                if m:
                    revs.add(m.group(1))
    if not revs:
        raise SystemExit(f"ERROR: mobile/pion.lock contains no entries for {repo_url}")
    if revs != {expected_rev}:
        raise SystemExit(f"ERROR: mobile/pion.lock {repo_url} revs {sorted(revs)} != {label} {expected_rev}")

# 2. iOS Info.plist validation is enforced via validate_ios_info_plist_file above.

# 3. iOS ExportOptions.plist validation
export_path = pkg_dir / "ios" / "ExportOptions.plist"
with export_path.open("rb") as f:
    export_opts = plistlib.load(f)
if export_opts.get("teamID") != "D9AAN3VJK8":
    raise SystemExit(f"ERROR: ExportOptions.plist teamID must be D9AAN3VJK8, got {export_opts.get('teamID')!r}")
if export_opts.get("method") != "app-store-connect":
    raise SystemExit("ERROR: ExportOptions.plist method must be app-store-connect")
if export_opts.get("signingStyle") != "manual":
    raise SystemExit("ERROR: ExportOptions.plist signingStyle must be manual")

# 4. Android AndroidManifest.xml validation
manifest_path = pkg_dir / "android" / "AndroidManifest.xml"
tree = ET.parse(manifest_path)
root = tree.getroot()
ns = "{http://schemas.android.com/apk/res/android}"

perms = {el.attrib.get(f"{ns}name", "") for el in root.findall("uses-permission")}
if "android.permission.INTERNET" not in perms:
    raise SystemExit("ERROR: AndroidManifest.xml must declare android.permission.INTERNET")
for forbidden_perm in (
    "android.permission.RECORD_AUDIO",
    "android.permission.CAMERA",
    "android.permission.REQUEST_INSTALL_PACKAGES",
):
    if forbidden_perm in perms:
        raise SystemExit(f"ERROR: AndroidManifest.xml must not declare unused permission {forbidden_perm}")

app = root.find("application")
if app is None:
    raise SystemExit("ERROR: AndroidManifest.xml missing <application>")
if app.attrib.get(f"{ns}allowBackup") != "false":
    raise SystemExit('ERROR: AndroidManifest.xml <application> must explicitly set android:allowBackup="false"')

meta = {
    el.attrib.get(f"{ns}name", ""): el.attrib.get(f"{ns}value", "")
    for el in app.findall("meta-data")
}
if meta.get("dev.invar.edge") != "true":
    raise SystemExit('ERROR: AndroidManifest.xml must set <meta-data android:name="dev.invar.edge" android:value="true" />')

activities = {el.attrib.get(f"{ns}name", ""): el for el in app.findall("activity")}
main_act = activities.get("dev.invar.MainActivity")
if main_act is None:
    raise SystemExit("ERROR: AndroidManifest.xml missing dev.invar.MainActivity")
cfg_changes = set(main_act.attrib.get(f"{ns}configChanges", "").split("|"))
for req_cfg in ("orientation", "screenSize", "smallestScreenSize", "screenLayout"):
    if req_cfg not in cfg_changes:
        raise SystemExit(f"ERROR: MainActivity configChanges missing {req_cfg}")

play_act = activities.get("surf.afk.zan.PlayAuthActivity")
if play_act is None:
    raise SystemExit("ERROR: AndroidManifest.xml missing surf.afk.zan.PlayAuthActivity")
if play_act.attrib.get(f"{ns}exported") != "false":
    raise SystemExit('ERROR: PlayAuthActivity must explicitly set android:exported="false"')

providers = {el.attrib.get(f"{ns}name", ""): el for el in app.findall("provider")}
play_init = providers.get("surf.afk.zan.PlayAuthInitProvider")
if play_init is None:
    raise SystemExit("ERROR: AndroidManifest.xml missing surf.afk.zan.PlayAuthInitProvider")
if play_init.attrib.get(f"{ns}exported") != "false":
    raise SystemExit('ERROR: PlayAuthInitProvider must explicitly set android:exported="false"')

manifest_text = manifest_path.read_text(encoding="utf-8")
if "com.googleusercontent.apps." in manifest_text:
    raise SystemExit("ERROR: AndroidManifest.xml must not register custom URL schemes for Android Google OAuth")

# 5. Android Gradle project static check
for req_gradle_file in ("settings.gradle.kts", "gradle.properties", "build.gradle.kts"):
    if not (pkg_dir / "android" / req_gradle_file).is_file():
        raise SystemExit(f"ERROR: missing mobile/packaging/android/{req_gradle_file}")

gradle_text = (pkg_dir / "android" / "build.gradle.kts").read_text(encoding="utf-8")
for req_token in (
    'namespace = "dev.invar"',
    "minSdk = 30",
    "compileSdk = 35",
    "targetSdk = 35",
    "ZAN_ANDROID_KEYSTORE_PATH",
    "ZAN_ANDROID_KEYSTORE_PASSWORD",
    "ZAN_ANDROID_KEY_ALIAS",
    "ZAN_ANDROID_KEY_PASSWORD",
    "androidx.webkit:webkit:1.15.0",
    "androidx.media3:media3-exoplayer:1.8.0",
    "play-services-auth",
    "AuthorizationClient",
):
    if req_token not in gradle_text:
        raise SystemExit(f"ERROR: build.gradle.kts missing expected token: {req_token}")
if re.search(r'storePassword\s*=\s*"[^"]+"', gradle_text) or re.search(r'keyPassword\s*=\s*"[^"]+"', gradle_text):
    raise SystemExit("ERROR: build.gradle.kts must not hardcode signing passwords")

print("OK: mobile packaging static checks passed (deps.env/pion.toml/pion.lock/host_entry aligned, iOS plists, Android Gradle/manifest)")
PY

  if command -v plutil >/dev/null 2>&1; then
    plutil -lint "$PKG_DIR/ios/Info.plist"
    plutil -lint "$PKG_DIR/ios/ExportOptions.plist"
  fi

  local javac_bin="" java_bin=""
  if [ -n "${JAVA_HOME:-}" ] && [ -x "$JAVA_HOME/bin/javac" ] && [ -x "$JAVA_HOME/bin/java" ]; then
    javac_bin="$JAVA_HOME/bin/javac"
    java_bin="$JAVA_HOME/bin/java"
  elif [ -x "/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home/bin/javac" ]; then
    javac_bin="/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home/bin/javac"
    java_bin="/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home/bin/java"
  elif command -v javac >/dev/null 2>&1 && command -v java >/dev/null 2>&1; then
    javac_bin="$(command -v javac)"
    java_bin="$(command -v java)"
  fi
  if [ -n "$javac_bin" ] && "$javac_bin" -version >/dev/null 2>&1; then
    ensure_tmp_root
    local jtest_tmp="$TMP_ROOT/playauth-jtest"
    rm -rf "$jtest_tmp"
    mkdir -p "$jtest_tmp"
    "$javac_bin" -d "$jtest_tmp" \
      "$PKG_DIR/android/src/main/java/surf/afk/zan/PlayAuthState.java" \
      "$PKG_DIR/android/test/surf/afk/zan/PlayAuthStateTest.java"
    "$java_bin" -cp "$jtest_tmp" surf.afk.zan.PlayAuthStateTest
    rm -rf "$jtest_tmp"
  else
    echo "[check-only] javac/java not available; skipped PlayAuthStateTest (install JDK 17+ to run Android Java unit tests)"
  fi

  local big_pad
  big_pad="$(python3 -c 'print("x" * 200000)')"
  verify_ios_device_build_version_output "$(printf 'cmd LC_BUILD_VERSION\nplatform 2\n%s\n' "$big_pad")"
  verify_ios_device_build_version_output "$(printf 'cmd LC_BUILD_VERSION\nplatform IOS')"
  local bad_platform
  for bad_platform in "platform 7" "platform 20" "platform IOSSIMULATOR"; do
    if verify_ios_device_build_version_output "$(printf 'cmd LC_BUILD_VERSION\n%s\n%s\n' "$bad_platform" "$big_pad")" >/dev/null 2>&1; then
      echo "ERROR: verify_ios_device_build_version_output unexpectedly accepted '$bad_platform'" >&2
      exit 1
    fi
  done
  verify_ios_privacy_hygiene_outputs "test-bin" "$(printf '/usr/lib/libSystem.B.dylib\n%s\n' "$big_pad")" "$(printf '_objc_msgSend\n%s\n' "$big_pad")"
  local bad_otool bad_nm
  bad_otool="$(printf '/System/Library/Frameworks/Photos.framework/Photos\n%s\n' "$big_pad")"
  bad_nm="$(printf '_OBJC_CLASS_$_PHPhotoLibrary\n%s\n' "$big_pad")"
  if (ulimit -n 4 2>/dev/null || true; verify_ios_privacy_hygiene_outputs "test-bin" "$bad_otool" "") >/dev/null 2>&1; then
    echo "ERROR: verify_ios_privacy_hygiene_outputs missed restricted framework under large output / low fd limit" >&2
    exit 1
  fi
  if (ulimit -n 4 2>/dev/null || true; verify_ios_privacy_hygiene_outputs "test-bin" "" "$bad_nm") >/dev/null 2>&1; then
    echo "ERROR: verify_ios_privacy_hygiene_outputs missed restricted symbol under large output / low fd limit" >&2
    exit 1
  fi
  echo "OK: iOS LC_BUILD_VERSION and privacy hygiene SIGPIPE/fd-limit regression checks passed"

  local pionc_bin
  pionc_bin="$(resolve_pionc_bin)"
  if [ -n "$pionc_bin" ]; then
    local ver_line
    ver_line="$("$pionc_bin" --version 2>&1)"
    if [[ "$ver_line" != *"git_rev=${PION_REV}"* ]]; then
      echo "ERROR: external pionc ($pionc_bin) does not match PION_REV=${PION_REV}: $ver_line" >&2
      exit 1
    fi
    echo "[check-only] external pionc version verified: git_rev=${PION_REV} (host_entry locked by mobile/packaging/host_entry/pion.lock)"
  else
    echo "[check-only] external pionc not on PATH; skipped compiler git_rev check (set PIONC to verify)"
  fi
}

resolve_pion_toolchain() {
  local rev10="${PION_REV:0:10}"
  if [ -z "${PIONC:-}" ]; then
    if [ -x "$HOME/.cache/shelf/pion-${rev10}-prebuilt/out/pionc2" ]; then
      PIONC="$HOME/.cache/shelf/pion-${rev10}-prebuilt/out/pionc2"
      export PION_STD_DIR="${PION_STD_DIR:-$HOME/.cache/shelf/pion-${rev10}-prebuilt/std}"
      export PION_QBE="${PION_QBE:-$HOME/.cache/shelf/pion-${rev10}-prebuilt/out/qbe}"
    elif [ -x "$HOME/.cache/pion-ui-toolchain/${PION_REV}/bin/pionc" ]; then
      PIONC="$HOME/.cache/pion-ui-toolchain/${PION_REV}/bin/pionc"
      if [ -x "$HOME/.cache/pion-ui-toolchain/${PION_REV}/bin/qbe" ]; then
        export PION_QBE="${PION_QBE:-$HOME/.cache/pion-ui-toolchain/${PION_REV}/bin/qbe}"
      fi
    elif command -v pionc >/dev/null 2>&1; then
      PIONC="$(command -v pionc)"
    else
      echo "ERROR: could not locate pionc for PION_REV=${PION_REV} (set PIONC)" >&2
      exit 1
    fi
  fi
  export PIONC

  # Ensure PION_SRC is available so pionc can cross-build libpionrt.a for iOS/Android targets.
  if [ -z "${PION_SRC:-}" ] || [ ! -f "${PION_SRC}/runtime/pion_rt.c" ]; then
    local cache_src="${XDG_CACHE_HOME:-$HOME/.cache}/zan-mobile/pion-src-${rev10}"
    if [ ! -f "$cache_src/runtime/pion_rt.c" ]; then
      echo "[toolchain] fetching AFK-surf/pion@${rev10} runtime sources into $cache_src..."
      mkdir -p "$(dirname "$cache_src")"
      local tmp_src
      tmp_src="$(mktemp -d "$(dirname "$cache_src")/pion-src-${rev10}.XXXXXX")"
      git init -q "$tmp_src"
      git -C "$tmp_src" remote add origin https://github.com/AFK-surf/pion.git
      git -C "$tmp_src" fetch -q --depth=1 origin "$PION_REV"
      git -C "$tmp_src" checkout -q FETCH_HEAD
      # Atomic move if target still absent; otherwise discard race loser cleanly.
      if [ ! -e "$cache_src" ]; then
        mv "$tmp_src" "$cache_src" 2>/dev/null || rm -rf "$tmp_src"
      else
        rm -rf "$tmp_src"
      fi
    fi
    [ -f "$cache_src/runtime/pion_rt.c" ] || { echo "ERROR: failed to stage PION_SRC at $cache_src" >&2; exit 1; }
    export PION_SRC="$cache_src"
  fi
}

validate_ios_info_plist_file() {
  local info_path="$1"
  python3 - "$info_path" <<'PY'
import pathlib, plistlib, re, sys

info_path = pathlib.Path(sys.argv[1])
rfc3986_scheme = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*$")

with info_path.open("rb") as f:
    info = plistlib.load(f)

if info.get("InvarEdge") is not True:
    raise SystemExit("ERROR: Info.plist must set InvarEdge = true")
if info.get("CADisableMinimumFrameDurationOnPhone") is not True:
    raise SystemExit("ERROR: Info.plist must set CADisableMinimumFrameDurationOnPhone = true")
if info.get("UIDeviceFamily") != [1, 2]:
    raise SystemExit(f"ERROR: Info.plist UIDeviceFamily must be [1, 2], got {info.get('UIDeviceFamily')!r}")
if info.get("UIRequiresFullScreen") is not False:
    raise SystemExit("ERROR: Info.plist must set UIRequiresFullScreen = false for iPad / iPhone Duo postures")
if info.get("LSRequiresIPhoneOS") is not True:
    raise SystemExit("ERROR: Info.plist must set LSRequiresIPhoneOS = true")
if info.get("ITSAppUsesNonExemptEncryption") is not False:
    raise SystemExit("ERROR: Info.plist must set ITSAppUsesNonExemptEncryption = false")
if not info.get("CFBundleIdentifier"):
    raise SystemExit("ERROR: Info.plist missing CFBundleIdentifier")

scene_manifest = info.get("UIApplicationSceneManifest")
if not isinstance(scene_manifest, dict):
    raise SystemExit("ERROR: Info.plist missing UIApplicationSceneManifest dict (required for iPhone Duo)")
if scene_manifest.get("UIApplicationSupportsMultipleScenes") is not False:
    raise SystemExit("ERROR: Info.plist UIApplicationSceneManifest.UIApplicationSupportsMultipleScenes must be false")
scene_cfgs = scene_manifest.get("UISceneConfigurations")
if not isinstance(scene_cfgs, dict):
    raise SystemExit("ERROR: Info.plist UIApplicationSceneManifest missing UISceneConfigurations dict")
app_scenes = scene_cfgs.get("UIWindowSceneSessionRoleApplication")
if (
    not isinstance(app_scenes, list)
    or len(app_scenes) != 1
    or not isinstance(app_scenes[0], dict)
    or app_scenes[0].get("UISceneConfigurationName") != "Default"
    or app_scenes[0].get("UISceneDelegateClassName") != "MBSceneDelegate"
):
    raise SystemExit(
        "ERROR: Info.plist UIWindowSceneSessionRoleApplication must contain exactly one entry "
        "with UISceneConfigurationName='Default' and UISceneDelegateClassName='MBSceneDelegate'"
    )

if info.get("UIApplicationSupportsIndirectInputEvents") is not True:
    raise SystemExit("ERROR: Info.plist must set UIApplicationSupportsIndirectInputEvents = true")
caps = info.get("UIRequiredDeviceCapabilities")
if caps != ["arm64"]:
    raise SystemExit(f"ERROR: Info.plist UIRequiredDeviceCapabilities must be ['arm64'], got {caps!r}")

for forbidden_key in (
    "NSMicrophoneUsageDescription",
    "NSCameraUsageDescription",
    "NSPhotoLibraryUsageDescription",
    "NSPhotoLibraryAddUsageDescription",
):
    if forbidden_key in info:
        raise SystemExit(f"ERROR: Info.plist must not declare unused privacy key {forbidden_key}")

url_schemes = []
for entry in info.get("CFBundleURLTypes", []):
    url_schemes.extend(entry.get("CFBundleURLSchemes", []))
if url_schemes != ["zan"]:
    raise SystemExit(f"ERROR: template Info.plist CFBundleURLSchemes must default to ['zan'] only, got {url_schemes!r}")
for s in url_schemes:
    if not rfc3986_scheme.match(s):
        raise SystemExit(f"ERROR: Info.plist contains non-RFC-3986 URL scheme: {s!r}")
PY
}

ios_sdk_version_ge() {
  local actual="$1"
  local min_ver="$2"
  python3 - "$actual" "$min_ver" <<'PY'
import re, sys

def parse_ver(raw: str):
    m = re.match(r"^(\d+)(?:\.(\d+))?(?:\.\d+)*$", raw.strip())
    if not m:
        return None
    return (int(m.group(1)), int(m.group(2) or 0))

a = parse_ver(sys.argv[1])
b = parse_ver(sys.argv[2])
if a is None or b is None or a < b:
    sys.exit(1)
PY
}

list_xcode_developer_dir_candidates() {
  local apps_dir="${1:-/Applications}"
  python3 - "$apps_dir" <<'PY'
import pathlib, re, sys

apps = pathlib.Path(sys.argv[1])
if not apps.is_dir():
    sys.exit(0)

cands = []
for p in apps.glob("Xcode_[0-9]*.app"):
    dev = p / "Contents" / "Developer"
    if not dev.is_dir():
        continue
    m = re.match(r"^Xcode_(\d+(?:\.\d+)*)(.*)\.app$", p.name)
    if not m:
        continue
    ver_parts = tuple(int(x) for x in m.group(1).split("."))
    padded = ver_parts + (0,) * max(0, 3 - len(ver_parts))
    is_stable = 1 if m.group(2) == "" else 0
    is_exact_27_3 = 1 if p.name == "Xcode_27.3.app" else 0
    cands.append(((padded, is_stable, is_exact_27_3, p.name), str(dev)))

cands.sort(key=lambda item: item[0], reverse=True)
for _, dev in cands:
    print(dev)

fallback = apps / "Xcode.app" / "Contents" / "Developer"
if fallback.is_dir():
    print(str(fallback))
PY
}

restore_developer_dir() {
  local was_set="$1"
  local orig_val="$2"
  if [ "$was_set" -eq 1 ]; then
    export DEVELOPER_DIR="$orig_val"
  else
    unset DEVELOPER_DIR
  fi
}

resolve_xcode_developer_dir() {
  local sdk="${1:-iphonesimulator}"
  local min_sdk_ver="${2:-}"
  local apps_dir="${XCODE_APPS_DIR:-/Applications}"
  local sdk_path="" cand_ver=""

  if [ -n "${DEVELOPER_DIR:-}" ]; then
    if [ ! -d "$DEVELOPER_DIR" ] \
      || ! sdk_path="$(xcrun --sdk "$sdk" --show-sdk-path 2>/dev/null)" \
      || [ -z "$sdk_path" ] \
      || [ ! -d "$sdk_path" ]; then
      echo "ERROR: explicit DEVELOPER_DIR='$DEVELOPER_DIR' is invalid or lacks usable ${sdk} SDK" >&2
      exit 1
    fi
    if [ -n "$min_sdk_ver" ]; then
      if ! cand_ver="$(xcrun --sdk "$sdk" --show-sdk-version 2>/dev/null)" \
        || [ -z "$cand_ver" ] \
        || ! ios_sdk_version_ge "$cand_ver" "$min_sdk_ver"; then
        echo "ERROR: explicit DEVELOPER_DIR='$DEVELOPER_DIR' provides ${sdk} SDK '${cand_ver:-<unknown>}' < ${min_sdk_ver} or xcrun failed" >&2
        exit 1
      fi
    fi
    return 0
  fi

  local cand
  while IFS= read -r cand; do
    [ -n "$cand" ] || continue
    [ -d "$cand" ] || continue
    if ! sdk_path="$(DEVELOPER_DIR="$cand" xcrun --sdk "$sdk" --show-sdk-path 2>/dev/null)" \
      || [ -z "$sdk_path" ] \
      || [ ! -d "$sdk_path" ]; then
      continue
    fi
    if [ -n "$min_sdk_ver" ]; then
      if ! cand_ver="$(DEVELOPER_DIR="$cand" xcrun --sdk "$sdk" --show-sdk-version 2>/dev/null)" \
        || [ -z "$cand_ver" ] \
        || ! ios_sdk_version_ge "$cand_ver" "$min_sdk_ver"; then
        continue
      fi
    fi
    export DEVELOPER_DIR="$cand"
    return 0
  done < <(list_xcode_developer_dir_candidates "$apps_dir")

  if sdk_path="$(xcrun --sdk "$sdk" --show-sdk-path 2>/dev/null)" \
    && [ -n "$sdk_path" ] \
    && [ -d "$sdk_path" ]; then
    if [ -n "$min_sdk_ver" ]; then
      if cand_ver="$(xcrun --sdk "$sdk" --show-sdk-version 2>/dev/null)" \
        && [ -n "$cand_ver" ] \
        && ios_sdk_version_ge "$cand_ver" "$min_sdk_ver"; then
        return 0
      fi
    else
      return 0
    fi
  fi

  if [ -n "$min_sdk_ver" ]; then
    echo "ERROR: Xcode with ${sdk} SDK >= ${min_sdk_ver} not found (set DEVELOPER_DIR)" >&2
  else
    echo "ERROR: Xcode with ${sdk} SDK not found (set DEVELOPER_DIR)" >&2
  fi
  exit 1
}

test_xcode_developer_dir_and_info_plist_contract() {
  ensure_tmp_root
  local td="${TMP_ROOT%/}/xcode-and-plist-contract-test"
  td="$(python3 -c 'import pathlib, sys; print(pathlib.Path(sys.argv[1]))' "$td")"
  rm -rf "$td"
  local fake_sdk="$td/fake-sdk"
  mkdir -p \
    "$fake_sdk" \
    "$td/apps/Xcode_27.0.0.app/Contents/Developer" \
    "$td/apps/Xcode_27.2.app/Contents/Developer" \
    "$td/apps/Xcode_27.3.app/Contents/Developer" \
    "$td/apps/Xcode.app/Contents/Developer"

  # 1. Xcode_27.0.0 + Xcode_27.3 -> must pick Xcode_27.3
  local picked
  picked="$(
    unset DEVELOPER_DIR
    XCODE_APPS_DIR="$td/apps"
    xcrun() { [ -d "${DEVELOPER_DIR:-}" ] && echo "$fake_sdk"; }
    resolve_xcode_developer_dir iphoneos
    printf '%s' "$DEVELOPER_DIR"
  )"
  if [ "$picked" != "$td/apps/Xcode_27.3.app/Contents/Developer" ]; then
    echo "ERROR: expected Xcode_27.3.app over Xcode_27.0.0.app, got '$picked'" >&2
    exit 1
  fi

  # 2. Numeric version sort: Xcode_27.10.app must rank above Xcode_27.3.app
  mkdir -p "$td/apps/Xcode_27.10.app/Contents/Developer"
  picked="$(
    unset DEVELOPER_DIR
    XCODE_APPS_DIR="$td/apps"
    xcrun() { [ -d "${DEVELOPER_DIR:-}" ] && echo "$fake_sdk"; }
    resolve_xcode_developer_dir iphoneos
    printf '%s' "$DEVELOPER_DIR"
  )"
  if [ "$picked" != "$td/apps/Xcode_27.10.app/Contents/Developer" ]; then
    echo "ERROR: expected Xcode_27.10.app above Xcode_27.3.app, got '$picked'" >&2
    exit 1
  fi

  # 3. Higher major version: Xcode_28.0.app must rank above Xcode_27.10.app & Xcode_27.3.app
  mkdir -p "$td/apps/Xcode_28.0.app/Contents/Developer"
  picked="$(
    unset DEVELOPER_DIR
    XCODE_APPS_DIR="$td/apps"
    xcrun() { [ -d "${DEVELOPER_DIR:-}" ] && echo "$fake_sdk"; }
    resolve_xcode_developer_dir iphoneos
    printf '%s' "$DEVELOPER_DIR"
  )"
  if [ "$picked" != "$td/apps/Xcode_28.0.app/Contents/Developer" ]; then
    echo "ERROR: expected Xcode_28.0.app above Xcode_27.10.app, got '$picked'" >&2
    exit 1
  fi

  # 4. Skip invalid top candidates and fall through to Xcode_27.3.app
  picked="$(
    unset DEVELOPER_DIR
    XCODE_APPS_DIR="$td/apps"
    xcrun() {
      [ "${DEVELOPER_DIR:-}" != "$td/apps/Xcode_28.0.app/Contents/Developer" ] \
        && [ "${DEVELOPER_DIR:-}" != "$td/apps/Xcode_27.10.app/Contents/Developer" ] \
        && [ -d "${DEVELOPER_DIR:-}" ] && echo "$fake_sdk"
    }
    resolve_xcode_developer_dir iphoneos
    printf '%s' "$DEVELOPER_DIR"
  )"
  if [ "$picked" != "$td/apps/Xcode_27.3.app/Contents/Developer" ]; then
    echo "ERROR: expected fallback to Xcode_27.3.app when higher candidates lack SDK, got '$picked'" >&2
    exit 1
  fi

  # 5. Min SDK version filter: Xcode_27.0.0 (27.0) + Xcode.app (27.3) with >= 27.3 must skip 27.0.0 and pick Xcode.app
  mkdir -p \
    "$td/apps_min/Xcode_27.0.0.app/Contents/Developer" \
    "$td/apps_min/Xcode.app/Contents/Developer"
  picked="$(
    unset DEVELOPER_DIR
    XCODE_APPS_DIR="$td/apps_min"
    xcrun() {
      if [ "${3:-}" = "--show-sdk-path" ]; then
        [ -d "${DEVELOPER_DIR:-}" ] && echo "$fake_sdk"
      elif [ "${3:-}" = "--show-sdk-version" ]; then
        if [[ "${DEVELOPER_DIR:-}" == */Xcode_27.0.0.app/* ]]; then
          echo "27.0"
        elif [[ "${DEVELOPER_DIR:-}" == */Xcode.app/* ]]; then
          echo "27.3"
        else
          return 1
        fi
      else
        return 1
      fi
    }
    resolve_xcode_developer_dir iphoneos 27.3
    printf '%s' "$DEVELOPER_DIR"
  )"
  if [ "$picked" != "$td/apps_min/Xcode.app/Contents/Developer" ]; then
    echo "ERROR: expected Xcode.app (27.3) over Xcode_27.0.0.app (27.0) for min SDK 27.3, got '$picked'" >&2
    exit 1
  fi

  # 6. Explicit DEVELOPER_DIR is preserved when valid
  picked="$(
    export DEVELOPER_DIR="$td/apps/Xcode.app/Contents/Developer"
    XCODE_APPS_DIR="$td/apps"
    xcrun() { [ -d "${DEVELOPER_DIR:-}" ] && echo "$fake_sdk"; }
    resolve_xcode_developer_dir iphoneos
    printf '%s' "$DEVELOPER_DIR"
  )"
  if [ "$picked" != "$td/apps/Xcode.app/Contents/Developer" ]; then
    echo "ERROR: expected explicit DEVELOPER_DIR to be preserved, got '$picked'" >&2
    exit 1
  fi

  # 7. Explicit DEVELOPER_DIR failing --show-sdk-path must fail closed (never silently fall back to Xcode_27.2.app)
  if (
    export DEVELOPER_DIR="$td/apps/Xcode_27.3.app/Contents/Developer"
    XCODE_APPS_DIR="$td/apps"
    xcrun() {
      [ "${DEVELOPER_DIR:-}" = "$td/apps/Xcode_27.2.app/Contents/Developer" ] && echo "$fake_sdk"
    }
    resolve_xcode_developer_dir iphoneos
  ) >/dev/null 2>&1; then
    echo "ERROR: explicit DEVELOPER_DIR with failing --show-sdk-path unexpectedly fell back" >&2
    exit 1
  fi

  # 8. Non-zero xcrun exit code (return 7) even with valid stdout path/version must be rejected
  picked="$(
    unset DEVELOPER_DIR
    XCODE_APPS_DIR="$td/apps"
    xcrun() {
      if [[ "${DEVELOPER_DIR:-}" == */Xcode_28.0.app/* ]] || [[ "${DEVELOPER_DIR:-}" == */Xcode_27.10.app/* ]]; then
        if [ "${3:-}" = "--show-sdk-path" ]; then
          echo "$fake_sdk"
        else
          echo "28.0"
        fi
        return 7
      fi
      if [[ "${DEVELOPER_DIR:-}" == */Xcode_27.3.app/* ]]; then
        if [ "${3:-}" = "--show-sdk-path" ]; then
          echo "$fake_sdk"
        else
          echo "27.3"
        fi
        return 0
      fi
      return 1
    }
    resolve_xcode_developer_dir iphoneos 27.3
    printf '%s' "$DEVELOPER_DIR"
  )"
  if [ "$picked" != "$td/apps/Xcode_27.3.app/Contents/Developer" ]; then
    echo "ERROR: expected non-zero xcrun (rc=7) candidates to be skipped in favor of Xcode_27.3.app, got '$picked'" >&2
    exit 1
  fi
  if (
    export DEVELOPER_DIR="$td/apps/Xcode_28.0.app/Contents/Developer"
    XCODE_APPS_DIR="$td/apps"
    xcrun() {
      if [ "${3:-}" = "--show-sdk-path" ]; then
        echo "$fake_sdk"
      else
        echo "28.0"
      fi
      return 7
    }
    resolve_xcode_developer_dir iphoneos 27.3
  ) >/dev/null 2>&1; then
    echo "ERROR: explicit DEVELOPER_DIR with non-zero xcrun (rc=7) unexpectedly passed" >&2
    exit 1
  fi

  # 9. Exit 0 with empty or non-existent SDK path must be skipped (auto) and fail closed (explicit)
  picked="$(
    unset DEVELOPER_DIR
    XCODE_APPS_DIR="$td/apps"
    xcrun() {
      if [[ "${DEVELOPER_DIR:-}" == */Xcode_28.0.app/* ]]; then
        [ "${3:-}" = "--show-sdk-path" ] && printf '\n' || echo "28.0"
        return 0
      fi
      if [[ "${DEVELOPER_DIR:-}" == */Xcode_27.10.app/* ]]; then
        [ "${3:-}" = "--show-sdk-path" ] && echo "$td/nonexistent-sdk" || echo "27.10"
        return 0
      fi
      if [[ "${DEVELOPER_DIR:-}" == */Xcode_27.3.app/* ]]; then
        [ "${3:-}" = "--show-sdk-path" ] && echo "$fake_sdk" || echo "27.3"
        return 0
      fi
      return 1
    }
    resolve_xcode_developer_dir iphoneos 27.3
    printf '%s' "$DEVELOPER_DIR"
  )"
  if [ "$picked" != "$td/apps/Xcode_27.3.app/Contents/Developer" ]; then
    echo "ERROR: expected empty/nonexistent SDK paths to be skipped in favor of Xcode_27.3.app, got '$picked'" >&2
    exit 1
  fi
  local bad_sdk_out
  for bad_sdk_out in "" "$td/nonexistent-sdk"; do
    if (
      export DEVELOPER_DIR="$td/apps/Xcode_27.3.app/Contents/Developer"
      XCODE_APPS_DIR="$td/apps"
      xcrun() { [ "${3:-}" = "--show-sdk-path" ] && printf '%s\n' "$bad_sdk_out" || echo "27.3"; return 0; }
      resolve_xcode_developer_dir iphoneos 27.3
    ) >/dev/null 2>&1; then
      echo "ERROR: explicit DEVELOPER_DIR with invalid SDK path '$bad_sdk_out' unexpectedly passed" >&2
      exit 1
    fi
  done

  # 10. Combined sim -> device flow must not pollute DEVELOPER_DIR across targets
  picked="$(
    unset DEVELOPER_DIR
    XCODE_APPS_DIR="$td/apps"
    xcrun() {
      local req_sdk="${2:-}"
      local req_flag="${3:-}"
      if [[ "${DEVELOPER_DIR:-}" == */Xcode_28.0.app/* ]]; then
        return 1
      fi
      if [[ "${DEVELOPER_DIR:-}" == */Xcode_27.10.app/* ]]; then
        [ "$req_sdk" = "iphonesimulator" ] || return 1
        [ "$req_flag" = "--show-sdk-path" ] && echo "$fake_sdk" || echo "27.10"
        return 0
      fi
      if [[ "${DEVELOPER_DIR:-}" == */Xcode_27.3.app/* ]]; then
        [ "$req_flag" = "--show-sdk-path" ] && echo "$fake_sdk" || echo "27.3"
        return 0
      fi
      return 1
    }
    local sim_orig_set=0 sim_orig_val=""
    [ -n "${DEVELOPER_DIR+x}" ] && { sim_orig_set=1; sim_orig_val="$DEVELOPER_DIR"; }
    resolve_xcode_developer_dir iphonesimulator
    sim_picked="$DEVELOPER_DIR"
    restore_developer_dir "$sim_orig_set" "$sim_orig_val"
    [ -z "${DEVELOPER_DIR+x}" ] || { echo "ERROR: DEVELOPER_DIR leaked after simulator restore" >&2; exit 1; }
    resolve_xcode_developer_dir iphoneos 27.3
    dev_picked="$DEVELOPER_DIR"
    printf '%s|%s' "$sim_picked" "$dev_picked"
  )"
  if [ "$picked" != "$td/apps/Xcode_27.10.app/Contents/Developer|$td/apps/Xcode_27.3.app/Contents/Developer" ]; then
    echo "ERROR: combined sim->device resolution failed: got '$picked'" >&2
    exit 1
  fi

  # 11. Distribution SDK version gate: 27.2 / 27.0 / invalid fail closed; 27.3 / 28.0 pass
  local bad_ver good_ver
  for bad_ver in "27.2" "27.2.9" "27.0" "26.4" "" "not-a-version"; do
    if ios_sdk_version_ge "$bad_ver" "27.3"; then
      echo "ERROR: ios_sdk_version_ge unexpectedly accepted '$bad_ver' >= 27.3" >&2
      exit 1
    fi
  done
  for good_ver in "27.3" "27.3.1" "27.10" "28.0"; do
    if ! ios_sdk_version_ge "$good_ver" "27.3"; then
      echo "ERROR: ios_sdk_version_ge unexpectedly rejected '$good_ver' >= 27.3" >&2
      exit 1
    fi
  done
  if (
    export DEVELOPER_DIR="$td/apps/Xcode_27.2.app/Contents/Developer"
    XCODE_APPS_DIR="$td/apps"
    xcrun() {
      if [ "${3:-}" = "--show-sdk-path" ]; then
        echo "$fake_sdk"
      elif [ "${3:-}" = "--show-sdk-version" ]; then
        echo "27.2"
      fi
    }
    resolve_xcode_developer_dir iphoneos 27.3
  ) >/dev/null 2>&1; then
    echo "ERROR: explicit DEVELOPER_DIR with SDK 27.2 unexpectedly passed min SDK 27.3" >&2
    exit 1
  fi

  # 9. Info.plist contract: template passes; missing/invalid/shadowed scene or extra capability fails closed
  validate_ios_info_plist_file "$PKG_DIR/ios/Info.plist"

  local bad_missing_scene="$td/Info-missing-scene.plist"
  local bad_wrong_delegate="$td/Info-wrong-delegate.plist"
  local bad_shadowed_scene="$td/Info-shadowed-scene.plist"
  local bad_missing_indirect="$td/Info-missing-indirect.plist"
  local bad_missing_arm64="$td/Info-missing-arm64.plist"
  local bad_extra_cap="$td/Info-extra-cap.plist"
  python3 - "$PKG_DIR/ios/Info.plist" \
    "$bad_missing_scene" "$bad_wrong_delegate" "$bad_shadowed_scene" \
    "$bad_missing_indirect" "$bad_missing_arm64" "$bad_extra_cap" <<'PY'
import copy, pathlib, plistlib, sys

with pathlib.Path(sys.argv[1]).open("rb") as f:
    base = plistlib.load(f)

p1 = copy.deepcopy(base)
p1.pop("UIApplicationSceneManifest", None)
with pathlib.Path(sys.argv[2]).open("wb") as f:
    plistlib.dump(p1, f, fmt=plistlib.FMT_XML)

p2 = copy.deepcopy(base)
p2["UIApplicationSceneManifest"]["UISceneConfigurations"]["UIWindowSceneSessionRoleApplication"][0]["UISceneDelegateClassName"] = "WrongSceneDelegate"
with pathlib.Path(sys.argv[3]).open("wb") as f:
    plistlib.dump(p2, f, fmt=plistlib.FMT_XML)

p3 = copy.deepcopy(base)
p3["UIApplicationSceneManifest"]["UISceneConfigurations"]["UIWindowSceneSessionRoleApplication"].insert(
    0,
    {"UISceneConfigurationName": "Default", "UISceneDelegateClassName": "Other"},
)
with pathlib.Path(sys.argv[4]).open("wb") as f:
    plistlib.dump(p3, f, fmt=plistlib.FMT_XML)

p4 = copy.deepcopy(base)
p4.pop("UIApplicationSupportsIndirectInputEvents", None)
with pathlib.Path(sys.argv[5]).open("wb") as f:
    plistlib.dump(p4, f, fmt=plistlib.FMT_XML)

p5 = copy.deepcopy(base)
p5["UIRequiredDeviceCapabilities"] = []
with pathlib.Path(sys.argv[6]).open("wb") as f:
    plistlib.dump(p5, f, fmt=plistlib.FMT_XML)

p6 = copy.deepcopy(base)
p6["UIRequiredDeviceCapabilities"] = ["arm64", 42]
with pathlib.Path(sys.argv[7]).open("wb") as f:
    plistlib.dump(p6, f, fmt=plistlib.FMT_XML)
PY

  local bad_plist
  for bad_plist in \
    "$bad_missing_scene" "$bad_wrong_delegate" "$bad_shadowed_scene" \
    "$bad_missing_indirect" "$bad_missing_arm64" "$bad_extra_cap"; do
    if validate_ios_info_plist_file "$bad_plist" >/dev/null 2>&1; then
      echo "ERROR: validate_ios_info_plist_file unexpectedly accepted $bad_plist" >&2
      exit 1
    fi
  done

  rm -rf "$td"
  echo "OK: Xcode 27.3+ developer dir resolution and iOS Info.plist scene contract self-tests passed"
}

resolve_gradle_bin() {
  if [ -n "${GRADLE_BIN:-}" ] && [ -x "$GRADLE_BIN" ]; then
    echo "$GRADLE_BIN"
    return 0
  fi
  if command -v gradle >/dev/null 2>&1; then
    command -v gradle
    return 0
  fi
  local cached
  cached="$(find "$HOME/.gradle/wrapper/dists" -maxdepth 5 -type f -name gradle -path '*/bin/gradle' 2>/dev/null | sort -V | tail -n 1 || true)"
  if [ -n "$cached" ] && [ -x "$cached" ]; then
    echo "$cached"
    return 0
  fi
  echo "ERROR: gradle not found on PATH or in ~/.gradle/wrapper/dists (set GRADLE_BIN)" >&2
  exit 1
}

inject_and_verify_ios_info_plist_oauth_scheme() {
  local plist_path="$1"
  local bundle_id="$2"
  local effective_ios_scheme="$3"

  if [ -n "$effective_ios_scheme" ]; then
    validate_rfc3986_scheme "$effective_ios_scheme"
    python3 - "$plist_path" "$effective_ios_scheme" <<'PY'
import pathlib, plistlib, sys
p = pathlib.Path(sys.argv[1])
scheme = sys.argv[2]
with p.open("rb") as f:
    data = plistlib.load(f)
url_types = data.get("CFBundleURLTypes", [])
if not url_types:
    raise SystemExit("ERROR: Info.plist missing CFBundleURLTypes")
existing_schemes = [
    s
    for entry in url_types
    if isinstance(entry, dict)
    for s in (entry.get("CFBundleURLSchemes") or [])
]
if scheme not in existing_schemes:
    schemes = url_types[0].setdefault("CFBundleURLSchemes", [])
    schemes.append(scheme)
with p.open("wb") as f:
    plistlib.dump(data, f, fmt=plistlib.FMT_XML)
PY
  fi

  if command -v plutil >/dev/null 2>&1; then
    plutil -lint "$plist_path" >/dev/null
  fi
  python3 - "$plist_path" "$bundle_id" "$effective_ios_scheme" <<'PY'
import pathlib, plistlib, re, sys
p = pathlib.Path(sys.argv[1])
expected_bid = sys.argv[2]
expected_scheme = sys.argv[3]
with p.open("rb") as f:
    data = plistlib.load(f)
if data.get("CFBundleIdentifier") != expected_bid:
    raise SystemExit(f"ERROR: built Info.plist CFBundleIdentifier {data.get('CFBundleIdentifier')!r} != {expected_bid!r}")
rfc3986 = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*$")
all_schemes = []
for entry in data.get("CFBundleURLTypes", []):
    for s in entry.get("CFBundleURLSchemes", []):
        if "ZAN_IOS_OAUTH_CLIENT_PREFIX" in s or not rfc3986.match(s):
            raise SystemExit(f"ERROR: built Info.plist contains invalid URL scheme: {s!r}")
        all_schemes.append(s)
if expected_scheme and expected_scheme not in all_schemes:
    raise SystemExit(
        f"ERROR: built Info.plist CFBundleURLSchemes missing expected OAuth scheme {expected_scheme!r}: {all_schemes!r}"
    )
PY
}

stage_ios_distribution_assets_and_metadata() {
  local app_dir="$1"
  local icon_bundle="$REPO_ROOT/scripts/release/Zan.icon"
  [ -d "$icon_bundle" ] || { echo "ERROR: missing official icon bundle: $icon_bundle" >&2; exit 1; }

  ensure_tmp_root
  printf 'APPL????' > "$app_dir/PkgInfo"

  local partial_plist="$TMP_ROOT/actool-partial.plist"
  rm -f "$partial_plist"
  echo "[ios-device] compiling AppIcon from $icon_bundle via xcrun actool..."
  xcrun actool "$icon_bundle" \
    --compile "$app_dir" \
    --output-format human-readable-text \
    --notices --warnings --errors \
    --output-partial-info-plist "$partial_plist" \
    --app-icon Zan \
    --include-all-app-icons \
    --enable-on-demand-resources NO \
    --development-region en \
    --platform iphoneos \
    --minimum-deployment-target 16.0 \
    --target-device iphone \
    --target-device ipad

  [ -s "$app_dir/Assets.car" ] || { echo "ERROR: actool did not produce non-empty $app_dir/Assets.car" >&2; exit 1; }
  [ -f "$partial_plist" ] || { echo "ERROR: actool did not produce $partial_plist" >&2; exit 1; }

  local sdk_version sdk_build platform_version platform_build xcode_ver_out build_os
  sdk_version="$(xcrun --sdk iphoneos --show-sdk-version)"
  sdk_build="$(xcrun --sdk iphoneos --show-sdk-build-version)"
  platform_version="$(xcrun --sdk iphoneos --show-sdk-platform-version 2>/dev/null || printf '%s' "$sdk_version")"
  platform_build="$(xcrun --sdk iphoneos --show-sdk-platform-build-version 2>/dev/null || printf '%s' "$sdk_build")"
  xcode_ver_out="$(xcodebuild -version)"
  build_os="$(sw_vers -buildVersion)"

  python3 - "$app_dir/Info.plist" "$partial_plist" "$sdk_version" "$sdk_build" "$platform_version" "$platform_build" "$xcode_ver_out" "$build_os" <<'PY'
import pathlib, plistlib, re, sys

info_p = pathlib.Path(sys.argv[1])
partial_p = pathlib.Path(sys.argv[2])
sdk_ver, sdk_build, plat_ver, plat_build, xcode_out, build_os = sys.argv[3:9]

with info_p.open("rb") as f:
    info = plistlib.load(f)
with partial_p.open("rb") as f:
    partial = plistlib.load(f)

if not isinstance(partial, dict) or not partial:
    raise SystemExit("ERROR: actool partial Info.plist is empty")

for k, v in partial.items():
    info[k] = v

icon_name = (
    ((partial.get("CFBundleIcons") or {}).get("CFBundlePrimaryIcon") or {}).get("CFBundleIconName")
    or partial.get("CFBundleIconName")
    or ""
)
if not isinstance(icon_name, str) or not icon_name.strip():
    raise SystemExit(f"ERROR: actool partial Info.plist missing CFBundleIconName: {partial!r}")

m_ver = re.search(r"Xcode\s+(\d+)\.(\d+)(?:\.(\d+))?", xcode_out)
m_bld = re.search(r"Build version\s+(\S+)", xcode_out)
if not m_ver or not m_bld:
    raise SystemExit(f"ERROR: failed to parse xcodebuild -version output: {xcode_out!r}")
dt_xcode = f"{int(m_ver.group(1)):02d}{int(m_ver.group(2))}{int(m_ver.group(3) or 0)}"
dt_xcode_build = m_bld.group(1)

meta = {
    "CFBundleIconName": icon_name,
    "CFBundleSupportedPlatforms": ["iPhoneOS"],
    "UIRequiredDeviceCapabilities": ["arm64"],
    "DTPlatformName": "iphoneos",
    "DTPlatformVersion": plat_ver,
    "DTPlatformBuild": plat_build,
    "DTSDKName": f"iphoneos{sdk_ver}",
    "DTSDKBuild": sdk_build,
    "DTXcode": dt_xcode,
    "DTXcodeBuild": dt_xcode_build,
    "DTCompiler": "com.apple.compilers.llvm.clang.1_0",
    "BuildMachineOSBuild": build_os,
}
for k, v in meta.items():
    if isinstance(v, str) and not v.strip():
        raise SystemExit(f"ERROR: distribution Info.plist metadata {k} resolved to empty string")
    info[k] = v

with info_p.open("wb") as f:
    plistlib.dump(info, f, fmt=plistlib.FMT_XML)
PY
}

stage_ios_info_plist_and_verify() {
  local app_dir="$1"
  local bin_path="$2"
  local bundle_id="$3"
  local effective_ios_scheme="$4"
  local signing_mode="${5:-development}"
  local ios_version="${6:-}"
  local ios_build="${7:-}"

  cp "$PKG_DIR/ios/Info.plist" "$app_dir/Info.plist"
  if [ "$bundle_id" != "surf.afk.zan" ]; then
    plutil -replace CFBundleIdentifier -string "$bundle_id" "$app_dir/Info.plist"
  fi
  if [ -n "$ios_version" ]; then
    plutil -replace CFBundleShortVersionString -string "$ios_version" "$app_dir/Info.plist"
  fi
  if [ -n "$ios_build" ]; then
    plutil -replace CFBundleVersion -string "$ios_build" "$app_dir/Info.plist"
  fi
  if [ "$signing_mode" = "distribution" ]; then
    stage_ios_distribution_assets_and_metadata "$app_dir"
  fi
  inject_and_verify_ios_info_plist_oauth_scheme "$app_dir/Info.plist" "$bundle_id" "$effective_ios_scheme"

  # Verify invar ios-privacy.md hygiene without swallowing otool/nm exit codes.
  local otool_out nm_out
  otool_out="$(otool -L "$bin_path")"
  nm_out="$(nm -u "$bin_path")"
  verify_ios_privacy_hygiene_outputs "$bin_path" "$otool_out" "$nm_out"
}

verify_ios_privacy_hygiene_outputs() {
  local bin_path="$1"
  local otool_out="$2"
  local nm_out="$3"
  local framework_re='Photos\.framework|Contacts\.framework'
  local symbol_re='[rR]ecordPermission|CategoryRecord|PlayAndRecord|inputNode|AVAudioRecorder|AVCapture|AVMediaType|UIImagePicker|PHPhotoLibrary|PHAsset|PHImageManager|CNContactStore'
  if [[ "$otool_out" =~ $framework_re ]]; then
    echo "ERROR: unexpected restricted framework linkage in $bin_path:" >&2
    grep -E "$framework_re" <<< "$otool_out" >&2 || true
    return 1
  fi
  if [[ "$nm_out" =~ $symbol_re ]]; then
    echo "ERROR: unexpected unrequested privacy API symbols in $bin_path:" >&2
    grep -E "$symbol_re" <<< "$nm_out" >&2 || true
    return 1
  fi
}

verify_ios_device_build_version_output() {
  local build_ver="$1"
  local platform_re='(^|[[:space:]])platform (2|IOS)($|[[:space:]])'
  if ! [[ "$build_ver" =~ $platform_re ]]; then
    echo "ERROR: built executable is not targeted for iOS device (LC_BUILD_VERSION platform != IOS/2):" >&2
    printf '%s\n' "$build_ver" >&2
    return 1
  fi
}

build_ios_sim() {
  local orig_developer_dir_set=0 orig_developer_dir=""
  if [ -n "${DEVELOPER_DIR+x}" ]; then
    orig_developer_dir_set=1
    orig_developer_dir="$DEVELOPER_DIR"
  fi
  resolve_pion_toolchain
  resolve_xcode_developer_dir iphonesimulator

  local ios_out="$OUT_DIR/ios-sim"
  local app_dir="$ios_out/Zan.app"
  local bin_path="$app_dir/Zan"
  local bundle_id="${IOS_BUNDLE_ID:-surf.afk.zan}"

  mkdir -p "$ios_out"
  rm -rf "$app_dir"
  mkdir -p "$app_dir"

  ensure_tmp_root
  local effective_ios_scheme build_entry_dir
  effective_ios_scheme="$(run_oauth_stage_py resolve-ios-scheme \
    "${ZAN_IOS_OAUTH_CLIENT_ID:-}" \
    "${ZAN_IOS_OAUTH_REVERSED_SCHEME:-}" \
    "${ZAN_ANDROID_OAUTH_CLIENT_ID:-}")"
  build_entry_dir="$(prepare_host_entry_dir)"

  echo "[ios-sim] SDK: $(xcrun --sdk iphonesimulator --show-sdk-path) ($(xcrun --sdk iphonesimulator --show-sdk-version))"
  echo "[ios-sim] compiling zan_mobile_host_entry for ios_sim_arm64..."
  "$PIONC" build --release --locked --target ios_sim_arm64 "$build_entry_dir" -o "$bin_path"

  stage_ios_info_plist_and_verify "$app_dir" "$bin_path" "$bundle_id" "$effective_ios_scheme"
  codesign --force --sign - "$app_dir" >/dev/null 2>&1

  local size_bytes sha256
  size_bytes="$(file_size_bytes "$bin_path")"
  sha256="$(shasum -a 256 "$bin_path" | awk '{print $1}')"
  echo "[ios-sim] BUILT (unsigned/ad-hoc simulator bundle, NOT App Store signed):"
  echo "  app_bundle: $app_dir"
  echo "  executable: $bin_path"
  echo "  arch:       $(lipo -info "$bin_path" 2>&1)"
  echo "  size_bytes: $size_bytes"
  echo "  sha256:     $sha256"
  restore_developer_dir "$orig_developer_dir_set" "$orig_developer_dir"
}

build_ios_device() {
  local orig_developer_dir_set=0 orig_developer_dir=""
  if [ -n "${DEVELOPER_DIR+x}" ]; then
    orig_developer_dir_set=1
    orig_developer_dir="$DEVELOPER_DIR"
  fi
  resolve_pion_toolchain
  if [ "$IOS_SIGNING_MODE" = "distribution" ]; then
    resolve_xcode_developer_dir iphoneos 27.3
  else
    resolve_xcode_developer_dir iphoneos
  fi
  ensure_tmp_root

  local sdk_ver
  sdk_ver="$(xcrun --sdk iphoneos --show-sdk-version)"
  if [ "$IOS_SIGNING_MODE" = "distribution" ]; then
    if ! ios_sdk_version_ge "$sdk_ver" "27.3"; then
      echo "ERROR: iOS distribution builds require iphoneos SDK >= 27.3 for iPhone Duo (found '$sdk_ver')" >&2
      exit 1
    fi
  fi

  local bundle_id="${IOS_BUNDLE_ID:-surf.afk.zan}"
  local profile_team_id=""
  local profile_plist="$TMP_ROOT/profile.plist"
  local entitlements_plist="$TMP_ROOT/ios-device-entitlements.plist"
  local sign_identity="$IOS_SIGN_IDENTITY"

  if [ "$IOS_UNSIGNED" -eq 0 ]; then
    [ -f "$IOS_PROFILE" ] || { echo "ERROR: provisioning profile not found: $IOS_PROFILE" >&2; exit 1; }
    if ! security cms -D -i "$IOS_PROFILE" > "$profile_plist" 2>/dev/null; then
      echo "ERROR: failed to decode provisioning profile '$IOS_PROFILE' via 'security cms -D'" >&2
      exit 1
    fi
    local parsed_pair
    parsed_pair="$(run_ios_device_py parse-profile "$profile_plist" "$IOS_TEAM_ID" "$IOS_BUNDLE_ID" "$entitlements_plist")"
    IFS=$'\t' read -r profile_team_id bundle_id <<< "$parsed_pair"

    local ids_file="$TMP_ROOT/identities.txt"
    security find-identity -v -p codesigning > "$ids_file"
    sign_identity="$(run_ios_device_py match-identity "$ids_file" "$profile_plist" "$sign_identity")"
  fi

  local ios_out="$OUT_DIR/ios-device"
  local app_dir="$ios_out/Zan.app"
  local bin_path="$app_dir/Zan"

  mkdir -p "$ios_out"
  rm -rf "$app_dir"
  mkdir -p "$app_dir"

  local effective_ios_scheme build_entry_dir
  effective_ios_scheme="$(run_oauth_stage_py resolve-ios-scheme \
    "${ZAN_IOS_OAUTH_CLIENT_ID:-}" \
    "${ZAN_IOS_OAUTH_REVERSED_SCHEME:-}" \
    "${ZAN_ANDROID_OAUTH_CLIENT_ID:-}")"
  build_entry_dir="$(prepare_host_entry_dir)"

  echo "[ios-device] SDK: $(xcrun --sdk iphoneos --show-sdk-path) ($(xcrun --sdk iphoneos --show-sdk-version))"
  echo "[ios-device] compiling zan_mobile_host_entry for ios_arm64 (bundle_id=${bundle_id})..."
  "$PIONC" build --release --locked --target ios_arm64 "$build_entry_dir" -o "$bin_path"

  local build_ver
  build_ver="$(otool -l "$bin_path" | grep -A 6 'LC_BUILD_VERSION')"
  verify_ios_device_build_version_output "$build_ver"

  stage_ios_info_plist_and_verify "$app_dir" "$bin_path" "$bundle_id" "$effective_ios_scheme" "$IOS_SIGNING_MODE" "$IOS_VERSION" "$IOS_BUILD"

  local sign_summary="unsigned (verification only; cannot install on device without --profile)"
  if [ "$IOS_UNSIGNED" -eq 0 ]; then
    cp "$IOS_PROFILE" "$app_dir/embedded.mobileprovision"
    codesign --force --sign "$sign_identity" --entitlements "$entitlements_plist" --timestamp=none "$app_dir"
    codesign --verify --deep --strict "$app_dir"
    sign_summary="signed (team=${profile_team_id}, identity=${sign_identity})"
  fi

  local size_bytes sha256
  size_bytes="$(file_size_bytes "$bin_path")"
  sha256="$(shasum -a 256 "$bin_path" | awk '{print $1}')"
  echo "[ios-device] BUILT (${sign_summary}):"
  echo "  app_bundle: $app_dir"
  echo "  executable: $bin_path"
  echo "  bundle_id:  $bundle_id"
  echo "  arch:       $(lipo -info "$bin_path" 2>&1)"
  echo "  size_bytes: $size_bytes"
  echo "  sha256:     $sha256"

  if [ "$DO_INSTALL" -eq 1 ]; then
    local devices_json="$TMP_ROOT/devicectl-devices.json"
    xcrun devicectl list devices --json-output "$devices_json" >/dev/null
    local selected_pair target_udid target_name
    selected_pair="$(run_ios_device_py select-device "$devices_json" "$IOS_DEVICE_ID")"
    IFS=$'\t' read -r target_udid target_name <<< "$selected_pair"
    run_ios_device_py check-device-provisioned "$profile_plist" "$target_udid"
    echo "[ios-device] installing $app_dir onto ${target_name} (${target_udid})..."
    xcrun devicectl device install app --device "$target_udid" "$app_dir"
    echo "[ios-device] INSTALLED on ${target_name} (${target_udid})"
  fi
  restore_developer_dir "$orig_developer_dir_set" "$orig_developer_dir"
}

extract_sha1_fingerprint() {
  local source_kind="${1:-apksigner}"
  python3 -c '
import re, sys
kind = sys.argv[1]
text = sys.stdin.read()
if kind == "apksigner":
    m = re.search(r"^\s*Signer #\d+ certificate SHA-1 digest:\s*([0-9A-Fa-f]{40})\s*$", text, re.MULTILINE)
    if m:
        h = m.group(1).upper()
        print(":".join(h[i : i + 2] for i in range(0, 40, 2)))
        sys.exit(0)
elif kind == "keytool":
    m = re.search(r"^\s*SHA1:\s*([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){19})\s*$", text, re.MULTILINE)
    if m:
        print(m.group(1).upper())
        sys.exit(0)
sys.exit(1)
' "$source_kind"
}

resolve_keytool_bin() {
  if [ -n "${JAVA_HOME:-}" ] && [ -x "$JAVA_HOME/bin/keytool" ]; then
    echo "$JAVA_HOME/bin/keytool"
  elif command -v keytool >/dev/null 2>&1; then
    command -v keytool
  elif [ -x "/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home/bin/keytool" ]; then
    echo "/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home/bin/keytool"
  else
    echo ""
  fi
}

resolve_apksigner_bin() {
  local bt_dir="${1:-}"
  if [ -n "$bt_dir" ] && [ -x "$bt_dir/apksigner" ]; then
    echo "$bt_dir/apksigner"
    return 0
  fi
  if command -v apksigner >/dev/null 2>&1; then
    command -v apksigner
    return 0
  fi
  local sdk_root cand
  for sdk_root in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" "$HOME/Library/Android/sdk"; do
    if [ -n "$sdk_root" ] && [ -d "$sdk_root/build-tools" ]; then
      cand="$(ls -d "$sdk_root"/build-tools/*/apksigner 2>/dev/null | sort -V | tail -n 1 || true)"
      if [ -n "$cand" ] && [ -x "$cand" ]; then
        echo "$cand"
        return 0
      fi
    fi
  done
  echo ""
}

verify_and_print_android_apk_signature() {
  local apk_path="$1"
  local mode="${2:-debug}"
  local bt_dir="${3:-}"
  local require_sha1="${4:-0}"
  local label="android-apk"
  [ "$mode" = "release" ] && label="android-release"
  [ "$mode" = "release" ] && require_sha1=1

  local apksigner_bin keytool_bin
  apksigner_bin="$(resolve_apksigner_bin "$bt_dir")"
  keytool_bin="$(resolve_keytool_bin)"

  if [ -n "$apksigner_bin" ]; then
    local verify_out="" verify_rc=0
    set +e
    verify_out="$("$apksigner_bin" verify --print-certs "$apk_path" 2>&1)"
    verify_rc=$?
    set -e
    if [ "$verify_rc" -ne 0 ]; then
      echo "ERROR: [$label] apksigner verify failed for $apk_path:" >&2
      printf '%s\n' "$verify_out" >&2
      return "$verify_rc"
    fi
    local sha1=""
    sha1="$(printf '%s\n' "$verify_out" | extract_sha1_fingerprint apksigner || true)"
    if [ -z "$sha1" ] && [ "$require_sha1" -eq 1 ]; then
      echo "ERROR: [$label] apksigner verified $apk_path but no valid SHA-1 certificate fingerprint was found" >&2
      return 1
    fi
    echo "  signing_verified: yes (apksigner)"
    if [ -n "$sha1" ]; then
      echo "  signing_sha1:     $sha1"
    else
      echo "  signing_sha1:     (apksigner verified; SHA-1 digest not found in output)"
    fi
    return 0
  fi

  if [ "$mode" = "release" ]; then
    echo "ERROR: [$label] apksigner not found (checked build-tools, PATH, ANDROID_HOME/ANDROID_SDK_ROOT/~/Library/Android/sdk); refusing unverified release APK" >&2
    return 1
  fi

  if [ -n "$keytool_bin" ]; then
    local kt_out="" kt_rc=0
    set +e
    kt_out="$("$keytool_bin" -printcert -jarfile "$apk_path" 2>&1)"
    kt_rc=$?
    set -e
    local sha1=""
    if [ "$kt_rc" -eq 0 ]; then
      sha1="$(printf '%s\n' "$kt_out" | extract_sha1_fingerprint keytool || true)"
    fi
    if [ -n "$sha1" ]; then
      echo "  signing_sha1:     $sha1"
      return 0
    fi
    if [ "$require_sha1" -eq 1 ]; then
      echo "ERROR: [$label] could not extract valid signing SHA-1 fingerprint from $apk_path (APK may be unsigned)" >&2
      return 1
    fi
    echo "  signing_sha1:     (unavailable via keytool -printcert)"
    return 0
  fi

  if [ "$require_sha1" -eq 1 ]; then
    echo "ERROR: [$label] neither apksigner nor keytool found; cannot extract signing SHA-1 fingerprint" >&2
    return 1
  fi
  echo "  signing_sha1:     (unavailable: neither apksigner nor keytool found)"
}

publish_verified_android_apk() {
  local src_apk="$1"
  local final_apk="$2"
  local mode="${3:-debug}"
  local bt_dir="${4:-}"
  local require_sha1="${5:-0}"
  local out_dir rc=0
  out_dir="$(dirname "$final_apk")" || return $?
  mkdir -p "$out_dir" || return $?
  local staged_apk=""
  staged_apk="$(mktemp "$out_dir/.$(basename "$final_apk").staging.XXXXXX")" || return $?
  if cp "$src_apk" "$staged_apk"; then
    :
  else
    rc=$?
    rm -f "$staged_apk"
    return "$rc"
  fi
  local sig_out="" sig_rc=0
  set +e
  sig_out="$(verify_and_print_android_apk_signature "$staged_apk" "$mode" "$bt_dir" "$require_sha1" 2>&1)"
  sig_rc=$?
  set -e
  if [ "$sig_rc" -ne 0 ]; then
    rm -f "$staged_apk"
    printf '%s\n' "$sig_out" >&2
    return "$sig_rc"
  fi
  if mv -f "$staged_apk" "$final_apk"; then
    :
  else
    rc=$?
    rm -f "$staged_apk"
    return "$rc"
  fi
  printf '%s\n' "$sig_out"
}

select_single_android_apk() {
  local apk_dir="$1"
  local mode="${2:-debug}"
  local candidates=()
  local item
  if [ "$mode" = "release" ]; then
    while IFS= read -r -d '' item; do
      [ -n "$item" ] && candidates+=("$item")
    done < <(find "$apk_dir" -maxdepth 2 -type f -name '*.apk' ! -name '*-unsigned.apk' -print0 2>/dev/null)
  else
    while IFS= read -r -d '' item; do
      [ -n "$item" ] && candidates+=("$item")
    done < <(find "$apk_dir" -maxdepth 2 -type f -name '*.apk' -print0 2>/dev/null)
  fi
  if [ "${#candidates[@]}" -eq 0 ]; then
    echo "ERROR: Gradle did not produce a${mode:+ $mode} APK under $apk_dir" >&2
    return 1
  fi
  if [ "${#candidates[@]}" -gt 1 ]; then
    echo "ERROR: found ${#candidates[@]} candidate $mode APKs under $apk_dir; refusing to silently pick first:" >&2
    printf '  - %s\n' "${candidates[@]}" >&2
    return 1
  fi
  printf '%s\n' "${candidates[0]}"
}

print_android_sha1_standalone() {
  set +x
  local keytool_bin
  keytool_bin="$(resolve_keytool_bin)"

  if [ -n "${ZAN_ANDROID_KEYSTORE_PATH:-}" ]; then
    local missing=()
    local var_name val
    for var_name in ZAN_ANDROID_KEYSTORE_PATH ZAN_ANDROID_KEYSTORE_PASSWORD ZAN_ANDROID_KEY_ALIAS; do
      val="${!var_name:-}"
      if [[ -z "${val//[[:space:]]/}" ]]; then
        missing+=("$var_name")
      fi
    done
    if [ "${#missing[@]}" -gt 0 ]; then
      echo "ERROR: --print-android-sha1 with ZAN_ANDROID_KEYSTORE_PATH requires: ${missing[*]}" >&2
      exit 2
    fi
    if [ ! -f "$ZAN_ANDROID_KEYSTORE_PATH" ] || [ ! -r "$ZAN_ANDROID_KEYSTORE_PATH" ]; then
      echo "ERROR: keystore file not found or not readable: $ZAN_ANDROID_KEYSTORE_PATH" >&2
      exit 2
    fi
    ZAN_ANDROID_KEYSTORE_PATH="$(resolve_canonical_file_path "$ZAN_ANDROID_KEYSTORE_PATH")"
    export ZAN_ANDROID_KEYSTORE_PATH
    [ -n "$keytool_bin" ] || { echo "ERROR: keytool not found on PATH or JAVA_HOME" >&2; exit 1; }
    local kt_out="" kt_rc=0
    set +e
    kt_out="$("$keytool_bin" -list -v -keystore "$ZAN_ANDROID_KEYSTORE_PATH" -alias "$ZAN_ANDROID_KEY_ALIAS" -storepass:env ZAN_ANDROID_KEYSTORE_PASSWORD 2>&1)"
    kt_rc=$?
    set -e
    if [ "$kt_rc" -ne 0 ]; then
      echo "ERROR: keytool failed to inspect keystore '$ZAN_ANDROID_KEYSTORE_PATH' (alias='$ZAN_ANDROID_KEY_ALIAS', rc=$kt_rc)" >&2
      exit 1
    fi
    local sha1=""
    sha1="$(printf '%s\n' "$kt_out" | extract_sha1_fingerprint keytool || true)"
    [ -n "$sha1" ] || { echo "ERROR: could not extract SHA-1 fingerprint from keytool output" >&2; exit 1; }
    echo "[android-sha1] keystore: $ZAN_ANDROID_KEYSTORE_PATH (alias=$ZAN_ANDROID_KEY_ALIAS)"
    echo "  signing_sha1:     $sha1"
    return 0
  fi

  if [ -f "$OUT_DIR/android-release/zan-mobile-release.apk" ]; then
    echo "[android-sha1] apk: $OUT_DIR/android-release/zan-mobile-release.apk"
    verify_and_print_android_apk_signature "$OUT_DIR/android-release/zan-mobile-release.apk" "release" "" 1
    return 0
  fi
  if [ -f "$OUT_DIR/android-apk/zan-mobile-debug.apk" ]; then
    echo "[android-sha1] apk: $OUT_DIR/android-apk/zan-mobile-debug.apk"
    verify_and_print_android_apk_signature "$OUT_DIR/android-apk/zan-mobile-debug.apk" "debug" "" 1
    return 0
  fi
  if [ -f "$HOME/.android/debug.keystore" ]; then
    [ -n "$keytool_bin" ] || { echo "ERROR: keytool not found on PATH or JAVA_HOME" >&2; exit 1; }
    local kt_out="" kt_rc=0
    set +e
    kt_out="$(ZAN_ANDROID_DEBUG_STOREPASS="android" "$keytool_bin" -list -v -keystore "$HOME/.android/debug.keystore" -alias androiddebugkey -storepass:env ZAN_ANDROID_DEBUG_STOREPASS 2>&1)"
    kt_rc=$?
    set -e
    if [ "$kt_rc" -ne 0 ]; then
      echo "ERROR: keytool failed to inspect $HOME/.android/debug.keystore (rc=$kt_rc)" >&2
      exit 1
    fi
    local sha1=""
    sha1="$(printf '%s\n' "$kt_out" | extract_sha1_fingerprint keytool || true)"
    [ -n "$sha1" ] || { echo "ERROR: could not extract SHA-1 fingerprint from $HOME/.android/debug.keystore" >&2; exit 1; }
    echo "[android-sha1] keystore: $HOME/.android/debug.keystore (alias=androiddebugkey)"
    echo "  signing_sha1:     $sha1"
    return 0
  fi

  echo "ERROR: --print-android-sha1 found no keystore or built APK; set ZAN_ANDROID_KEYSTORE_PATH/ZAN_ANDROID_KEYSTORE_PASSWORD/ZAN_ANDROID_KEY_ALIAS or build with --android-apk / --android-release first" >&2
  exit 2
}

install_android_apk() {
  local apk_path="$1"
  local serial="${2:-}"
  [ -f "$apk_path" ] || { echo "ERROR: Android APK not found for install: $apk_path" >&2; return 1; }
  local adb_bin
  adb_bin="$(command -v adb 2>/dev/null || true)"
  [ -n "$adb_bin" ] || { echo "ERROR: adb not found on PATH (install Android platform-tools)" >&2; return 1; }
  if [ -n "$serial" ]; then
    echo "[android-install] installing $apk_path onto device serial=$serial..."
    "$adb_bin" -s "$serial" install -r "$apk_path"
  else
    echo "[android-install] installing $apk_path via adb..."
    "$adb_bin" install -r "$apk_path"
  fi
}

build_android_apk() {
  set +x
  local mode="${1:-debug}"
  local label="android-apk"
  local gradle_task="assembleDebug"
  local apk_subdir="debug"
  local out_subdir="android-apk"
  local out_filename="zan-mobile-debug.apk"
  local summary_desc="Gradle debug APK, NOT Play Store release signed"

  if [ "$mode" = "release" ]; then
    validate_android_release_env
    label="android-release"
    gradle_task="assembleRelease"
    apk_subdir="release"
    out_subdir="android-release"
    out_filename="zan-mobile-release.apk"
    summary_desc="Gradle signed release APK via ZAN_ANDROID_KEYSTORE_*"
  fi

  resolve_pion_toolchain

  local app_id="${ZAN_ANDROID_APP_ID:-surf.afk.zan}"
  validate_android_app_id "$app_id"

  local sdk="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
  [ -d "$sdk" ] || { echo "ERROR: ANDROID_HOME not found at $sdk" >&2; exit 1; }
  export ANDROID_HOME="$sdk"
  export ANDROID_SDK_ROOT="$sdk"

  if [ -z "${JAVA_HOME:-}" ]; then
    if [ -d "/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home" ]; then
      export JAVA_HOME="/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home"
    elif [ -x /usr/libexec/java_home ]; then
      JAVA_HOME="$(/usr/libexec/java_home -v 17 2>/dev/null || /usr/libexec/java_home)"
      export JAVA_HOME
    fi
  fi
  export PATH="${JAVA_HOME:+$JAVA_HOME/bin:}$sdk/platform-tools:$PATH"

  local ndk_dir bt_dir gradle_bin
  ndk_dir="${ANDROID_NDK_HOME:-$(ls -d "$sdk"/ndk/* 2>/dev/null | sort -V | tail -n 1 || true)}"
  [ -n "$ndk_dir" ] && [ -d "$ndk_dir" ] || { echo "ERROR: Android NDK not found under $sdk/ndk" >&2; exit 1; }
  export ANDROID_NDK_HOME="$ndk_dir"

  bt_dir="$(ls -d "$sdk"/build-tools/* 2>/dev/null | sort -V | tail -n 1 || true)"
  [ -n "$bt_dir" ] && [ -x "$bt_dir/aapt2" ] && [ -x "$bt_dir/dexdump" ] || { echo "ERROR: Android build-tools (aapt2/dexdump) not found under $sdk/build-tools" >&2; exit 1; }

  gradle_bin="$(resolve_gradle_bin)"

  # Locate pinned invar checkout for Android host Java sources & resources (read-only).
  # Newer pionc uses sparse checkouts for `subdir` deps, so fall back to caching
  # the exact pinned `android/` subtree under ~/.cache/zan-mobile/invar-android-<INVAR_REV>.
  local invar_dir="$HOME/.cache/pion/git/checkouts/$INVAR_REV"
  if [ ! -d "$invar_dir/android/app/src/main/java/dev/invar" ]; then
    local cache_invar="${XDG_CACHE_HOME:-$HOME/.cache}/zan-mobile/invar-android-${INVAR_REV}"
    if [ ! -d "$cache_invar/android/app/src/main/java/dev/invar" ]; then
      echo "[$label] fetching pinned AFK-surf/invar@${INVAR_REV:0:10} android host sources into $cache_invar..."
      mkdir -p "$(dirname "$cache_invar")"
      TMP_INVAR="$(mktemp -d "$(dirname "$cache_invar")/invar-android-${INVAR_REV:0:10}.XXXXXX")"
      git init -q "$TMP_INVAR"
      git -C "$TMP_INVAR" remote add origin https://github.com/AFK-surf/invar.git
      git -C "$TMP_INVAR" sparse-checkout init --cone
      git -C "$TMP_INVAR" sparse-checkout set android
      git -C "$TMP_INVAR" fetch -q --depth=1 --filter=blob:none origin "$INVAR_REV"
      git -C "$TMP_INVAR" checkout -q FETCH_HEAD
      if python3 - "$TMP_INVAR" "$cache_invar" <<'PY'
import os, sys
try:
    os.rename(sys.argv[1], sys.argv[2])
except OSError:
    sys.exit(1)
PY
      then
        TMP_INVAR=""
      else
        rm -rf "$TMP_INVAR"
        TMP_INVAR=""
      fi
    fi
    if [ ! -d "$cache_invar/android/app/src/main/java/dev/invar" ]; then
      echo "ERROR: invar android host cache missing expected sources at $cache_invar" >&2
      exit 1
    fi
    local cached_rev
    cached_rev="$(git -C "$cache_invar" rev-parse HEAD 2>/dev/null || true)"
    if [ "$cached_rev" != "$INVAR_REV" ]; then
      echo "ERROR: invar android host cache at $cache_invar has HEAD '$cached_rev' != expected '$INVAR_REV'" >&2
      exit 1
    fi
    invar_dir="$cache_invar"
  fi
  [ -d "$invar_dir/android/app/src/main/java/dev/invar" ] || { echo "ERROR: invar android host sources missing at $invar_dir" >&2; exit 1; }

  ensure_tmp_root
  local build_entry_dir
  build_entry_dir="$(prepare_host_entry_dir)"
  local stage_jni="$TMP_ROOT/jniLibs"
  local gradle_build="$TMP_ROOT/gradle-build"
  mkdir -p "$stage_jni/arm64-v8a" "$gradle_build"

  echo "[$label] gradle: $gradle_bin, ndk: $(basename "$ndk_dir"), build-tools: $(basename "$bt_dir")"
  echo "[$label] compiling libinvar_android.so (android_arm64, --entry-symbol invar_main)..."
  "$PIONC" build --release --locked --target android_arm64 --entry-symbol invar_main \
    --emit-cdylib "$stage_jni/arm64-v8a/libinvar_android.so" "$build_entry_dir"

  echo "[$label] running Gradle $gradle_task (isolated build & cache dirs)..."
  ZAN_ANDROID_APP_ID="$app_id" "$gradle_bin" --no-daemon \
    --project-cache-dir "$TMP_ROOT/gradle-project-cache" \
    -p "$PKG_DIR/android" \
    -PzanInvarAndroidDir="$invar_dir/android" \
    -PzanAndroidJniLibsDir="$stage_jni" \
    -PzanAndroidBuildDir="$gradle_build" \
    "$gradle_task"

  local built_apk=""
  built_apk="$(select_single_android_apk "$gradle_build/outputs/apk/$apk_subdir" "$mode")"

  # Verify merged manifest minSdk=30 and required runtime DEX classes BEFORE publishing to final output.
  local badging_file="$TMP_ROOT/badging.txt"
  local dex_file="$TMP_ROOT/dexdump.txt"
  "$bt_dir/aapt2" dump badging "$built_apk" > "$badging_file"
  if ! grep -Eq "^(minSdkVersion|sdkVersion):'30'$" "$badging_file"; then
    echo "ERROR: expected minSdkVersion:'30' / sdkVersion:'30' in APK badging:" >&2
    head -n 10 "$badging_file" >&2
    exit 1
  fi
  "$bt_dir/dexdump" -f "$built_apk" > "$dex_file"
  local req_class
  for req_class in \
    "Lkotlin/jvm/internal/Intrinsics;" \
    "Lkotlinx/coroutines/CoroutineScope;" \
    "Landroidx/webkit/WebViewCompat;" \
    "Lcom/google/android/gms/auth/api/identity/AuthorizationClient;" \
    "Lsurf/afk/zan/PlayAuthBridge;" \
    "Lsurf/afk/zan/PlayAuthActivity;" \
    "Lsurf/afk/zan/PlayAuthInitProvider;"; do
    if ! grep -Fq "$req_class" "$dex_file"; then
      echo "ERROR: built APK DEX is missing required runtime class $req_class" >&2
      exit 1
    fi
  done

  local apk_out="$OUT_DIR/$out_subdir"
  local final_apk="$apk_out/$out_filename"
  local require_sha1=0
  if [ "$mode" = "release" ] || [ "$DO_PRINT_ANDROID_SHA1" -eq 1 ]; then
    require_sha1=1
  fi
  local sig_summary
  sig_summary="$(publish_verified_android_apk "$built_apk" "$final_apk" "$mode" "$bt_dir" "$require_sha1")"

  local size_bytes sha256
  size_bytes="$(file_size_bytes "$final_apk")"
  sha256="$(shasum -a 256 "$final_apk" | awk '{print $1}')"
  echo "[$label] BUILT ($summary_desc):"
  echo "  apk_path:         $final_apk"
  echo "  app_id:           $app_id"
  echo "  min_sdk:          30"
  echo "  size_bytes:       $size_bytes"
  echo "  sha256:           $sha256"
  printf '%s\n' "$sig_summary"

  if [ "$DO_INSTALL" -eq 1 ]; then
    install_android_apk "$final_apk" "$ANDROID_SERIAL_ARG"
    echo "[$label] INSTALLED${ANDROID_SERIAL_ARG:+ on serial=$ANDROID_SERIAL_ARG}"
  fi
}

# Standalone --print-android-sha1 skips full static self-tests for fast inspection (and avoids self-test recursion).
if [ "$DO_PRINT_ANDROID_SHA1" -eq 1 ] && [ "$DO_CHECK" -eq 0 ] && [ "$DO_IOS_SIM" -eq 0 ] && [ "$DO_IOS_DEVICE" -eq 0 ] && [ "$DO_ANDROID_APK" -eq 0 ] && [ "$DO_ANDROID_RELEASE" -eq 0 ]; then
  print_android_sha1_standalone
  exit 0
fi

# Always run static validation first.
run_check_only

if [ "$DO_IOS_SIM" -eq 1 ]; then
  build_ios_sim
fi

if [ "$DO_IOS_DEVICE" -eq 1 ]; then
  build_ios_device
fi

if [ "$DO_ANDROID_APK" -eq 1 ]; then
  build_android_apk debug
fi

if [ "$DO_ANDROID_RELEASE" -eq 1 ]; then
  build_android_apk release
fi
