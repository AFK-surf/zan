#!/usr/bin/env bash
# Reproducible Zan Mobile host packaging preflight & unsigned debug host builder.
#
# Usage:
#   bash mobile/scripts/build-mobile-hosts.sh --check-only
#   bash mobile/scripts/build-mobile-hosts.sh --ios-sim [--out-dir <dir>]
#   bash mobile/scripts/build-mobile-hosts.sh --ios-device --unsigned [--out-dir <dir>]
#   bash mobile/scripts/build-mobile-hosts.sh --ios-device --profile <path.mobileprovision> [--install] [--device <udid>] [--sign-identity <id>] [--bundle-id <id>] [--team-id <id>] [--out-dir <dir>]
#   bash mobile/scripts/build-mobile-hosts.sh --android-apk [--out-dir <dir>]
#   bash mobile/scripts/build-mobile-hosts.sh --ios-sim --android-apk [--out-dir <dir>]
#
# Output bundles produced by --ios-sim (ad-hoc signed simulator .app),
# --ios-device (unsigned verification or local development-signed .app), and
# --android-apk (Gradle assembleDebug .apk) are strictly local/debug
# verification artifacts and must never be treated as App Store / Play release builds.
set -euo pipefail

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
IOS_UNSIGNED=0
IOS_INSTALL=0
IOS_DEVICE_ID=""
IOS_DEVICE_EXPLICIT=0
IOS_SIGN_IDENTITY=""
IOS_PROFILE=""
IOS_BUNDLE_ID="${ZAN_IOS_BUNDLE_ID:-}"
IOS_BUNDLE_ID_EXPLICIT=0
IOS_TEAM_ID=""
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
        if not RFC3986_SCHEME_RE.fullmatch(ios_scheme):
            raise ValueError(f"ZAN_IOS_OAUTH_REVERSED_SCHEME is not valid RFC 3986: {ios_scheme!r}")
        effective_ios_scheme = ios_scheme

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
Usage: build-mobile-hosts.sh [--check-only] [--ios-sim] [--ios-device ...] [--android-apk] [--out-dir <dir>]

Options:
  --check-only             Run fast static manifest/plist/gradle/pin validation and offline self-tests.
  --ios-sim                Build unsigned (ad-hoc) iOS Simulator arm64 Zan.app bundle.
  --ios-device             Build iOS physical-device arm64 (iphoneos SDK) Zan.app bundle.
  --unsigned               With --ios-device: build unsigned Zan.app for compile verification only.
  --profile <path>         With --ios-device: path to development .mobileprovision profile.
  --sign-identity <id>     With --ios-device --profile: codesign identity name or SHA-1 (auto-matched by Team ID if omitted).
  --bundle-id <id>         Override iOS CFBundleIdentifier (validated against --profile if provided).
  --team-id <id>           Expected 10-character Apple Developer Team ID (validated against --profile).
  --install                With --ios-device --profile: install signed Zan.app via xcrun devicectl.
  --device <udid>          With --install: target physical iOS device UDID, CoreDevice ID, or name.
  --android-apk            Build Android arm64-v8a debug APK via Gradle (assembleDebug).
  --out-dir <dir>          Output directory (default: out/mobile-hosts; cannot be empty or /).
EOF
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

validate_ios_device_flags() {
  if [ "$DO_CHECK" -eq 1 ] && { [ "$DO_IOS_SIM" -eq 1 ] || [ "$DO_IOS_DEVICE" -eq 1 ] || [ "$DO_ANDROID_APK" -eq 1 ]; }; then
    echo "ERROR: --check-only cannot be combined with --ios-sim, --ios-device, or --android-apk" >&2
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
  if [ "$DO_IOS_DEVICE" -eq 0 ]; then
    if [ "$IOS_UNSIGNED" -eq 1 ] || [ "$IOS_INSTALL" -eq 1 ] || [ "$IOS_DEVICE_EXPLICIT" -eq 1 ] || [ -n "$IOS_SIGN_IDENTITY" ] || [ -n "$IOS_PROFILE" ] || [ -n "$IOS_TEAM_ID" ]; then
      echo "ERROR: --unsigned, --profile, --sign-identity, --team-id, --install, and --device require --ios-device" >&2
      exit 2
    fi
    return 0
  fi
  if [ "$IOS_DEVICE_EXPLICIT" -eq 1 ]; then
    if [ "$IOS_INSTALL" -eq 0 ]; then
      echo "ERROR: --device requires --install" >&2
      exit 2
    fi
    if [[ -z "${IOS_DEVICE_ID// /}" ]]; then
      echo "ERROR: --device must be non-empty" >&2
      exit 2
    fi
  fi
  if [ "$IOS_UNSIGNED" -eq 1 ]; then
    if [ -n "$IOS_PROFILE" ] || [ -n "$IOS_SIGN_IDENTITY" ] || [ "$IOS_INSTALL" -eq 1 ]; then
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
    "--ios-device --unsigned --bundle-id invalid_bundle"; do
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
    DO_CHECK=0 DO_IOS_SIM=0 DO_IOS_DEVICE=0 DO_ANDROID_APK=1
    IOS_BUNDLE_ID="invalid_ios_bundle" IOS_BUNDLE_ID_EXPLICIT=0
    IOS_UNSIGNED=0 IOS_INSTALL=0 IOS_DEVICE_EXPLICIT=0 IOS_DEVICE_ID="" IOS_SIGN_IDENTITY="" IOS_PROFILE="" IOS_TEAM_ID=""
    validate_ios_device_flags
  ) || { echo "ERROR: invalid ZAN_IOS_BUNDLE_ID unexpectedly broke --android-apk validation" >&2; exit 1; }
  echo "OK: iOS device CLI flag validation negative checks passed"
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

while [ "$#" -gt 0 ]; do
  case "$1" in
    --check-only) DO_CHECK=1 ;;
    --ios-sim) DO_IOS_SIM=1 ;;
    --ios-device) DO_IOS_DEVICE=1 ;;
    --unsigned) IOS_UNSIGNED=1 ;;
    --install) IOS_INSTALL=1 ;;
    --device)
      shift
      [ "$#" -gt 0 ] || { echo "ERROR: --device requires a device UDID or name" >&2; exit 2; }
      IOS_DEVICE_ID="$1"
      IOS_DEVICE_EXPLICIT=1
      ;;
    --sign-identity)
      shift
      [ "$#" -gt 0 ] || { echo "ERROR: --sign-identity requires an identity name or SHA-1" >&2; exit 2; }
      IOS_SIGN_IDENTITY="$1"
      ;;
    --profile)
      shift
      [ "$#" -gt 0 ] || { echo "ERROR: --profile requires a .mobileprovision path" >&2; exit 2; }
      IOS_PROFILE="$1"
      ;;
    --bundle-id)
      shift
      [ "$#" -gt 0 ] || { echo "ERROR: --bundle-id requires a bundle identifier" >&2; exit 2; }
      IOS_BUNDLE_ID="$1"
      IOS_BUNDLE_ID_EXPLICIT=1
      ;;
    --team-id)
      shift
      [ "$#" -gt 0 ] || { echo "ERROR: --team-id requires an Apple Team ID" >&2; exit 2; }
      IOS_TEAM_ID="$1"
      ;;
    --android-apk) DO_ANDROID_APK=1 ;;
    --out-dir)
      shift
      [ "$#" -gt 0 ] || { echo "ERROR: --out-dir requires a path" >&2; exit 2; }
      OUT_DIR="$1"
      ;;
    -h|--help) usage; exit 0 ;;
    *) echo "ERROR: unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

if [ "$DO_CHECK" -eq 0 ] && [ "$DO_IOS_SIM" -eq 0 ] && [ "$DO_IOS_DEVICE" -eq 0 ] && [ "$DO_ANDROID_APK" -eq 0 ]; then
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
  validate_android_app_id "${ZAN_ANDROID_APP_ID:-surf.afk.zan}"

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

# 2. iOS Info.plist validation (invar@c13bb377 / docs/upgrade/ios-privacy.md)
info_path = pkg_dir / "ios" / "Info.plist"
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

resolve_xcode_developer_dir() {
  local sdk="${1:-iphonesimulator}"
  if xcrun --sdk "$sdk" --show-sdk-path >/dev/null 2>&1; then
    return 0
  fi
  local cand
  for cand in /Applications/Xcode_27.app/Contents/Developer /Applications/Xcode.app/Contents/Developer; do
    if [ -d "$cand" ] && DEVELOPER_DIR="$cand" xcrun --sdk "$sdk" --show-sdk-path >/dev/null 2>&1; then
      export DEVELOPER_DIR="$cand"
      return 0
    fi
  done
  echo "ERROR: Xcode with ${sdk} SDK not found (set DEVELOPER_DIR)" >&2
  exit 1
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

stage_ios_info_plist_and_verify() {
  local app_dir="$1"
  local bin_path="$2"
  local bundle_id="$3"
  local effective_ios_scheme="$4"

  cp "$PKG_DIR/ios/Info.plist" "$app_dir/Info.plist"
  if [ "$bundle_id" != "surf.afk.zan" ]; then
    plutil -replace CFBundleIdentifier -string "$bundle_id" "$app_dir/Info.plist"
  fi
  if [ -n "$effective_ios_scheme" ]; then
    validate_rfc3986_scheme "$effective_ios_scheme"
    python3 - "$app_dir/Info.plist" "$effective_ios_scheme" <<'PY'
import pathlib, plistlib, sys
p = pathlib.Path(sys.argv[1])
scheme = sys.argv[2]
with p.open("rb") as f:
    data = plistlib.load(f)
url_types = data.get("CFBundleURLTypes", [])
if not url_types:
    raise SystemExit("ERROR: Info.plist missing CFBundleURLTypes")
schemes = url_types[0].setdefault("CFBundleURLSchemes", [])
if scheme not in schemes:
    schemes.append(scheme)
with p.open("wb") as f:
    plistlib.dump(data, f, fmt=plistlib.FMT_XML)
PY
  fi

  # Post-build Info.plist verification: valid XML, RFC 3986 schemes only, zero placeholder strings.
  plutil -lint "$app_dir/Info.plist"
  python3 - "$app_dir/Info.plist" "$bundle_id" <<'PY'
import pathlib, plistlib, re, sys
p = pathlib.Path(sys.argv[1])
expected_bid = sys.argv[2]
with p.open("rb") as f:
    data = plistlib.load(f)
if data.get("CFBundleIdentifier") != expected_bid:
    raise SystemExit(f"ERROR: built Info.plist CFBundleIdentifier {data.get('CFBundleIdentifier')!r} != {expected_bid!r}")
rfc3986 = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*$")
for entry in data.get("CFBundleURLTypes", []):
    for s in entry.get("CFBundleURLSchemes", []):
        if "ZAN_IOS_OAUTH_CLIENT_PREFIX" in s or not rfc3986.match(s):
            raise SystemExit(f"ERROR: built Info.plist contains invalid URL scheme: {s!r}")
PY

  # Verify invar ios-privacy.md hygiene without swallowing otool/nm exit codes.
  local otool_out nm_out
  otool_out="$(otool -L "$bin_path")"
  if printf '%s\n' "$otool_out" | grep -Eq 'Photos\.framework|Contacts\.framework'; then
    echo "ERROR: unexpected restricted framework linkage in $bin_path:" >&2
    printf '%s\n' "$otool_out" | grep -E 'Photos\.framework|Contacts\.framework' >&2
    exit 1
  fi
  nm_out="$(nm -u "$bin_path")"
  if printf '%s\n' "$nm_out" | grep -Eq '[rR]ecordPermission|CategoryRecord|PlayAndRecord|inputNode|AVAudioRecorder|AVCapture|AVMediaType|UIImagePicker|PHPhotoLibrary|PHAsset|PHImageManager|CNContactStore'; then
    echo "ERROR: unexpected unrequested privacy API symbols in $bin_path:" >&2
    printf '%s\n' "$nm_out" | grep -E '[rR]ecordPermission|CategoryRecord|PlayAndRecord|inputNode|AVAudioRecorder|AVCapture|AVMediaType|UIImagePicker|PHPhotoLibrary|PHAsset|PHImageManager|CNContactStore' >&2
    exit 1
  fi
}

build_ios_sim() {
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
}

build_ios_device() {
  resolve_pion_toolchain
  resolve_xcode_developer_dir iphoneos
  ensure_tmp_root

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
  if ! printf '%s\n' "$build_ver" | grep -Eq 'platform (2|IOS)($|[[:space:]])'; then
    echo "ERROR: built executable is not targeted for iOS device (LC_BUILD_VERSION platform != IOS/2):" >&2
    printf '%s\n' "$build_ver" >&2
    exit 1
  fi

  stage_ios_info_plist_and_verify "$app_dir" "$bin_path" "$bundle_id" "$effective_ios_scheme"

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

  if [ "$IOS_INSTALL" -eq 1 ]; then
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
}

build_android_apk() {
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
      echo "[android-apk] fetching pinned AFK-surf/invar@${INVAR_REV:0:10} android host sources into $cache_invar..."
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

  echo "[android-apk] gradle: $gradle_bin, ndk: $(basename "$ndk_dir"), build-tools: $(basename "$bt_dir")"
  echo "[android-apk] compiling libinvar_android.so (android_arm64, --entry-symbol invar_main)..."
  "$PIONC" build --release --locked --target android_arm64 --entry-symbol invar_main \
    --emit-cdylib "$stage_jni/arm64-v8a/libinvar_android.so" "$build_entry_dir"

  echo "[android-apk] running Gradle assembleDebug (isolated build & cache dirs)..."
  ZAN_ANDROID_APP_ID="$app_id" "$gradle_bin" --no-daemon \
    --project-cache-dir "$TMP_ROOT/gradle-project-cache" \
    -p "$PKG_DIR/android" \
    -PzanInvarAndroidDir="$invar_dir/android" \
    -PzanAndroidJniLibsDir="$stage_jni" \
    -PzanAndroidBuildDir="$gradle_build" \
    assembleDebug

  local built_apk
  built_apk="$(find "$gradle_build/outputs/apk/debug" -maxdepth 2 -name '*.apk' | sort | head -n 1 || true)"
  [ -f "$built_apk" ] || { echo "ERROR: Gradle assembleDebug did not produce an APK under $gradle_build/outputs/apk/debug" >&2; exit 1; }

  local apk_out="$OUT_DIR/android-apk"
  local final_apk="$apk_out/zan-mobile-debug.apk"
  mkdir -p "$apk_out"
  cp "$built_apk" "$final_apk"

  # Verify merged manifest minSdk=30 and required runtime DEX classes (no silent missing runtime deps).
  local badging_file="$TMP_ROOT/badging.txt"
  local dex_file="$TMP_ROOT/dexdump.txt"
  "$bt_dir/aapt2" dump badging "$final_apk" > "$badging_file"
  if ! grep -Eq "^(minSdkVersion|sdkVersion):'30'$" "$badging_file"; then
    echo "ERROR: expected minSdkVersion:'30' / sdkVersion:'30' in APK badging:" >&2
    head -n 10 "$badging_file" >&2
    exit 1
  fi
  "$bt_dir/dexdump" -f "$final_apk" > "$dex_file"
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

  local size_bytes sha256
  size_bytes="$(file_size_bytes "$final_apk")"
  sha256="$(shasum -a 256 "$final_apk" | awk '{print $1}')"
  echo "[android-apk] BUILT (Gradle debug APK, NOT Play Store release signed):"
  echo "  apk_path:   $final_apk"
  echo "  app_id:     $app_id"
  echo "  min_sdk:    30"
  echo "  size_bytes: $size_bytes"
  echo "  sha256:     $sha256"
}

# Always run static validation first.
run_check_only

if [ "$DO_IOS_SIM" -eq 1 ]; then
  build_ios_sim
fi

if [ "$DO_IOS_DEVICE" -eq 1 ]; then
  build_ios_device
fi

if [ "$DO_ANDROID_APK" -eq 1 ]; then
  build_android_apk
fi
