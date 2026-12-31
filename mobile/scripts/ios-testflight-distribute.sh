#!/usr/bin/env bash
# Poll App Store Connect until the uploaded iOS build's processingState is VALID,
# then ensure it is distributed to the configured internal beta group (default: Internal Testers).
#
# Usage:
#   mobile/scripts/ios-testflight-distribute.sh [--platform IOS]
#   mobile/scripts/ios-testflight-distribute.sh --self-test
set -euo pipefail

D=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
fail() { echo "ios-testflight-distribute: $*" >&2; exit 1; }

parse_build_state() {
  python3 - "$1" <<'PY'
import json, sys
with open(sys.argv[1], "r", encoding="utf-8") as f:
    data = json.load(f).get("data")
if not isinstance(data, list) or len(data) > 1:
    sys.stderr.write("ios-testflight-distribute: invalid ASC build response\n")
    sys.exit(1)
if not data:
    print("NOT_VISIBLE\t")
    sys.exit(0)
state = (data[0].get("attributes") or {}).get("processingState") or "NOT_VISIBLE"
print(f"{state}\t{data[0].get('id') or ''}")
PY
}

parse_internal_group() {
  python3 - "$1" "$2" <<'PY'
import json, sys
with open(sys.argv[1], "r", encoding="utf-8") as f:
    data = json.load(f).get("data") or []
name = sys.argv[2]
if len(data) != 1:
    sys.stderr.write(f'ios-testflight-distribute: expected 1 group named "{name}", got {len(data)}\n')
    sys.exit(1)
attrs = data[0].get("attributes") or {}
if attrs.get("isInternalGroup") is not True or attrs.get("name") != name:
    sys.stderr.write(f'ios-testflight-distribute: group "{name}" is not an internal group\n')
    sys.exit(1)
gid = data[0].get("id") or ""
if not gid:
    sys.stderr.write("ios-testflight-distribute: missing betaGroup id\n")
    sys.exit(1)
print(f"{gid}\t{'true' if attrs.get('hasAccessToAllBuilds') is True else 'false'}")
PY
}

is_auto_group_error() {
  python3 - "$1" <<'PY'
import json, sys
try:
    doc = json.load(open(sys.argv[1], "r", encoding="utf-8"))
except (OSError, ValueError):
    sys.exit(1)
errors = doc.get("errors") if isinstance(doc, dict) else None
if not isinstance(errors, list) or len(errors) != 1 or not isinstance(errors[0], dict):
    sys.exit(1)
e = errors[0]
sys.exit(not (
    e.get("code") == "ENTITY_UNPROCESSABLE"
    and e.get("detail") == "Cannot add internal group to a build."
))
PY
}

is_transient_missing_build_error() {
  python3 - "$1" "$2" <<'PY'
import json, re, sys
path, build_id = sys.argv[1:3]
if not build_id:
    sys.exit(1)
try:
    with open(path, "r", encoding="utf-8") as f:
        doc = json.load(f)
except (OSError, ValueError):
    sys.exit(1)
errors = doc.get("errors") if isinstance(doc, dict) else None
if not isinstance(errors, list) or len(errors) != 1 or not isinstance(errors[0], dict):
    sys.exit(1)
e = errors[0]
allowed_codes = {
    "ENTITY_ERROR",
    "ENTITY_ERROR.RELATIONSHIP.INVALID",
    "NOT_FOUND",
    "ENTITY_UNPROCESSABLE",
}
code = e.get("code")
detail = e.get("detail")
if not isinstance(code, str) or code not in allowed_codes or not isinstance(detail, str):
    sys.exit(1)
pat = re.compile(
    r"no resource of type ['\"]builds['\"]\s+with id\s+['\"]" + re.escape(build_id) + r"['\"]",
    re.IGNORECASE,
)
sys.exit(0 if pat.search(detail) else 1)
PY
}

asc_get() {
  curl --fail --silent --show-error --globoff --max-time 60 \
    -H "Authorization: Bearer $ASC_TOKEN" "https://api.appstoreconnect.apple.com/v1/$1"
}

asc_post() {
  local status curl_status=0
  status=$(curl --fail-with-body --silent --show-error --globoff --max-time 60 -X POST \
    -H "Authorization: Bearer $ASC_TOKEN" -H 'Content-Type: application/json' --data-binary @- \
    --output "$2" --write-out '%{http_code}' "https://api.appstoreconnect.apple.com/v1/$1") || curl_status=$?
  printf '%s' "$status"
  [[ "$curl_status" = 0 && "$status" == 2?? ]]
}

fetch_build() {
  local app_id=$1 version=$2 build=$3
  asc_get "builds?filter[app]=$app_id&filter[preReleaseVersion.platform]=IOS&filter[version]=$build&filter[preReleaseVersion.version]=$version&limit=2"
}

assign_build_to_group() {
  local app_id=$1 build_id=$2 group_name=$3 release_build=$4 tmp_dir=$5
  local encoded_group group_query parsed group_id automatic post_status
  local group_json="$tmp_dir/group.json" post_json="$tmp_dir/post.json" post_err="$tmp_dir/post.err"
  encoded_group=$(python3 -c 'import urllib.parse, sys; print(urllib.parse.quote(sys.argv[1]))' "$group_name")
  group_query="betaGroups?filter[app]=$app_id&filter[name]=$encoded_group&fields[betaGroups]=name,isInternalGroup,hasAccessToAllBuilds&limit=2"
  asc_get "$group_query" > "$group_json"
  parsed=$(parse_internal_group "$group_json" "$group_name")
  IFS=$'\t' read -r group_id automatic <<< "$parsed"

  local auto_summary="Build $release_build is VALID. \"$group_name\" automatically receives all builds."
  if [ "$automatic" = true ]; then
    echo "$auto_summary"
    echo "$auto_summary" >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
    return 0
  fi

  local attempt=0 max_retries=3
  while :; do
    if post_status=$(printf '{"data":[{"type":"builds","id":"%s"}]}' "$build_id" |
      asc_post "betaGroups/$group_id/relationships/builds" "$post_json" 2> "$post_err"); then
      local msg="Build $release_build added to \"$group_name\"."
      echo "$msg"
      echo "$msg" >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
      return 0
    fi
    if [ "$post_status" = 422 ] && is_auto_group_error "$post_json" &&
      asc_get "$group_query" > "$group_json" &&
      parsed=$(parse_internal_group "$group_json" "$group_name") &&
      [ "$parsed" = "$group_id"$'\ttrue' ]; then
      echo "$auto_summary"
      echo "$auto_summary" >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
      return 0
    fi
    if [ "$post_status" = 422 ] && is_transient_missing_build_error "$post_json" "$build_id" &&
      [ "$attempt" -lt "$max_retries" ]; then
      attempt=$((attempt + 1))
      sleep "${ASC_ASSIGN_RETRY_SECONDS:-15}"
      continue
    fi
    break
  done

  printf 'ios-testflight-distribute: ASC group assignment failed (HTTP status %s)\n' "${post_status:-unavailable}" >&2
  [ ! -f "$post_err" ] || cat "$post_err" >&2
  [ ! -f "$post_json" ] || cat "$post_json" >&2
  return 1
}

run_distribute() {
  local platform="IOS"
  while [ $# -gt 0 ]; do
    case "$1" in
      --platform) [ $# -ge 2 ] || fail "--platform needs a value"; platform=$2; shift 2 ;;
      *) fail "unknown argument: $1" ;;
    esac
  done
  [ "$platform" = IOS ] || fail "only --platform IOS is supported (got '$platform')"
  [[ ${RELEASE_BUILD:-} =~ ^[1-9][0-9]*$ ]] || fail "RELEASE_BUILD must be a positive integer"
  [[ ${RELEASE_VERSION:-} =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]] || fail "RELEASE_VERSION must be strict semver (major.minor.patch without leading zeros)"
  [[ ${ASC_KEY_ID:-} =~ ^[A-Z0-9]{10}$ ]] || fail "invalid ASC_KEY_ID"
  [ -n "${ASC_ISSUER_ID:-}" ] || fail "ASC_ISSUER_ID is required"
  [ -n "${ASC_PRIVATE_KEY_B64:-}" ] || fail "ASC_PRIVATE_KEY_B64 is required"
  [[ ${ASC_APP_ID:-} =~ ^[1-9][0-9]+$ ]] || fail "ASC_APP_ID must be numeric"
  ASC_BUNDLE_ID=${ASC_BUNDLE_ID:-surf.afk.zan}
  local internal_group=${IOS_TESTFLIGHT_GROUP:-Internal Testers}

  umask 077
  _ZAN_TMP=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/zan-ios-dist.XXXXXX")
  trap 'rm -rf "$_ZAN_TMP"' EXIT INT TERM
  local p8="$_ZAN_TMP/AuthKey_${ASC_KEY_ID}.p8"
  printf '%s' "$ASC_PRIVATE_KEY_B64" | base64 --decode > "$p8"

  ASC_TOKEN=$(bash "$D/ios-testflight-upload.sh" --jwt "$ASC_KEY_ID" "$ASC_ISSUER_ID" "$p8")
  asc_get "apps/$ASC_APP_ID" > "$_ZAN_TMP/app.json"
  python3 - "$_ZAN_TMP/app.json" "$ASC_APP_ID" "$ASC_BUNDLE_ID" <<'PY'
import json, sys
d = (json.load(open(sys.argv[1], "r", encoding="utf-8")).get("data") or {})
if d.get("type") != "apps" or d.get("id") != sys.argv[2] or (d.get("attributes") or {}).get("bundleId") != sys.argv[3]:
    sys.stderr.write("ios-testflight-distribute: ASC app/bundle mismatch\n")
    sys.exit(1)
PY

  local tries=${ASC_POLL_TRIES:-35} missed=0 build="" parsed state
  while :; do
    ASC_TOKEN=$(bash "$D/ios-testflight-upload.sh" --jwt "$ASC_KEY_ID" "$ASC_ISSUER_ID" "$p8")
    if fetch_build "$ASC_APP_ID" "$RELEASE_VERSION" "$RELEASE_BUILD" > "$_ZAN_TMP/build.json"; then
      missed=0
      parsed=$(parse_build_state "$_ZAN_TMP/build.json")
      state=${parsed%%	*}
      build=${parsed#*	}
      echo "build $RELEASE_BUILD: $state"
      case "$state" in
        VALID) [ -n "$build" ] || fail "VALID build missing id"; break ;;
        NOT_VISIBLE | PROCESSING) ;;
        *) fail "Apple rejected build $RELEASE_BUILD: $state" ;;
      esac
    else
      missed=$((missed + 1))
      [ "$missed" -lt 5 ] || fail "five ASC requests failed in a row"
    fi
    tries=$((tries - 1))
    [ "$tries" -gt 0 ] || fail "build $RELEASE_BUILD still $state after ${ASC_POLL_TRIES:-35} polls"
    sleep "${ASC_POLL_SECONDS:-30}"
  done

  assign_build_to_group "$ASC_APP_ID" "$build" "$internal_group" "$RELEASE_BUILD" "$_ZAN_TMP"
}

self_test() {
  _ZAN_TMP=$(mktemp -d "${TMPDIR:-/tmp}/zan-ios-dist-test.XXXXXX")
  trap 'rm -rf "$_ZAN_TMP"' EXIT INT TERM
  local group="Internal Testers"

  printf '{"data":[]}\n' > "$_ZAN_TMP/empty.json"
  printf '{"data":[{"type":"builds","id":"b1","attributes":{"processingState":"PROCESSING"}}]}\n' > "$_ZAN_TMP/proc.json"
  printf '{"data":[{"type":"builds","id":"b42","attributes":{"processingState":"VALID"}}]}\n' > "$_ZAN_TMP/valid.json"
  printf '{"data":[{"type":"builds","id":"b42","attributes":{"processingState":"INVALID"}}]}\n' > "$_ZAN_TMP/invalid.json"

  [ "$(parse_build_state "$_ZAN_TMP/empty.json")" = $'NOT_VISIBLE\t' ]
  [ "$(parse_build_state "$_ZAN_TMP/proc.json")" = $'PROCESSING\tb1' ]
  [ "$(parse_build_state "$_ZAN_TMP/valid.json")" = $'VALID\tb42' ]
  [ "$(parse_build_state "$_ZAN_TMP/invalid.json")" = $'INVALID\tb42' ]

  printf '{"data":[{"type":"betaGroups","id":"g1","attributes":{"name":"Internal Testers","isInternalGroup":true,"hasAccessToAllBuilds":true}}]}\n' > "$_ZAN_TMP/group-auto.json"
  printf '{"data":[{"type":"betaGroups","id":"g1","attributes":{"name":"Internal Testers","isInternalGroup":true,"hasAccessToAllBuilds":false}}]}\n' > "$_ZAN_TMP/group-manual.json"
  printf '{"data":[{"type":"betaGroups","id":"g1","attributes":{"name":"Internal Testers","isInternalGroup":true}}]}\n' > "$_ZAN_TMP/group-legacy.json"
  printf '{"data":[{"type":"betaGroups","id":"g2","attributes":{"name":"Internal Testers","isInternalGroup":false}}]}\n' > "$_ZAN_TMP/group-ext.json"
  printf '{"data":[]}\n' > "$_ZAN_TMP/group-empty.json"

  [ "$(parse_internal_group "$_ZAN_TMP/group-auto.json" "$group")" = $'g1\ttrue' ]
  [ "$(parse_internal_group "$_ZAN_TMP/group-manual.json" "$group")" = $'g1\tfalse' ]
  [ "$(parse_internal_group "$_ZAN_TMP/group-legacy.json" "$group")" = $'g1\tfalse' ]
  if parse_internal_group "$_ZAN_TMP/group-ext.json" "$group" >/dev/null 2>&1; then fail "external group accepted"; fi
  if parse_internal_group "$_ZAN_TMP/group-empty.json" "$group" >/dev/null 2>&1; then fail "empty group accepted"; fi

  printf '{"errors":[{"status":"422","code":"ENTITY_UNPROCESSABLE","title":"Builds cannot be assigned to this internal group.","detail":"Cannot add internal group to a build."}]}\n' > "$_ZAN_TMP/auto-err.json"
  printf '{"errors":[{"status":"422","code":"ENTITY_UNPROCESSABLE","title":"Builds cannot be assigned to this internal group.","detail":"A different error occurred."}]}\n' > "$_ZAN_TMP/other-err.json"
  is_auto_group_error "$_ZAN_TMP/auto-err.json"
  if is_auto_group_error "$_ZAN_TMP/other-err.json"; then fail "unrelated 422 accepted"; fi

  # Test assign_build_to_group: auto group, manual 204, 422 reread-true, 422 reread-false.
  (
    GITHUB_STEP_SUMMARY="$_ZAN_TMP/summary.md"
    asc_get() { cat "$_ZAN_TMP/group-auto.json"; }
    asc_post() { fail "auto group must not POST"; }
    assign_build_to_group 1234567890 b42 "$group" 42 "$_ZAN_TMP" >/dev/null

    asc_get() { cat "$_ZAN_TMP/group-manual.json"; }
    asc_post() { printf '204'; return 0; }
    assign_build_to_group 1234567890 b42 "$group" 42 "$_ZAN_TMP" >/dev/null

    calls=0
    asc_get() {
      calls=$((calls + 1))
      [ "$calls" -eq 1 ] && cat "$_ZAN_TMP/group-manual.json" || cat "$_ZAN_TMP/group-auto.json"
    }
    asc_post() { cp "$_ZAN_TMP/auto-err.json" "$2"; printf '422'; return 1; }
    assign_build_to_group 1234567890 b42 "$group" 42 "$_ZAN_TMP" >/dev/null

    asc_get() { cat "$_ZAN_TMP/group-manual.json"; }
    asc_post() { cp "$_ZAN_TMP/auto-err.json" "$2"; printf '422'; return 1; }
    if assign_build_to_group 1234567890 b42 "$group" 42 "$_ZAN_TMP" >/dev/null 2>&1; then
      fail "422 reread with hasAccessToAllBuilds=false unexpectedly succeeded"
    fi

    # Transient 422 "no resource of type 'builds'" (including JSON-escaped \u0027 quotes)
    # recovers for matching build_id; wrong build_id or multi-error/FORBIDDEN fails immediately.
    printf '{"errors":[{"status":"422","code":"ENTITY_ERROR","detail":"There is no resource of type \\u0027builds\\u0027 with id \\u0027b42\\u0027."}]}\n' > "$_ZAN_TMP/transient-err.json"
    printf '{"errors":[{"status":"422","code":"ENTITY_ERROR","detail":"There is no resource of type '\''builds'\'' with id '\''b888'\''."}]}\n' > "$_ZAN_TMP/transient-wrong-id.json"
    printf '{"errors":[{"status":"422","code":"ENTITY_ERROR","detail":"There is no resource of type '\''builds'\'' with id '\''b420'\''."}]}\n' > "$_ZAN_TMP/transient-prefix-id.json"
    printf '{"errors":[{"status":"422","code":"ENTITY_ERROR","detail":"For request b42: There is no resource of type '\''builds'\'' with id '\''b888'\''."}]}\n' > "$_ZAN_TMP/transient-req-id-mismatch.json"
    printf '{"errors":[{"status":"403","code":"FORBIDDEN","detail":"Forbidden"},{"status":"422","code":"ENTITY_ERROR","detail":"There is no resource of type '\''builds'\'' with id '\''b42'\''."}]}\n' > "$_ZAN_TMP/transient-multi-err.json"
    ASC_ASSIGN_RETRY_SECONDS=0
    local transient_flag="$_ZAN_TMP/transient.seen"
    rm -f "$transient_flag"
    asc_get() { cat "$_ZAN_TMP/group-manual.json"; }
    asc_post() {
      if [ ! -e "$transient_flag" ]; then
        : > "$transient_flag"
        cp "$_ZAN_TMP/transient-err.json" "$2"
        printf '422'
        return 1
      fi
      printf '204'
      return 0
    }
    assign_build_to_group 1234567890 b42 "$group" 42 "$_ZAN_TMP" >/dev/null

    asc_post() { cp "$_ZAN_TMP/transient-err.json" "$2"; printf '422'; return 1; }
    if assign_build_to_group 1234567890 b42 "$group" 42 "$_ZAN_TMP" >/dev/null 2>&1; then
      fail "persistent 422 no resource of type 'builds' unexpectedly succeeded"
    fi

    for bad_err in "$_ZAN_TMP/transient-wrong-id.json" "$_ZAN_TMP/transient-prefix-id.json" "$_ZAN_TMP/transient-req-id-mismatch.json" "$_ZAN_TMP/transient-multi-err.json"; do
      rm -f "$transient_flag"
      asc_post() {
        if [ ! -e "$transient_flag" ]; then
          : > "$transient_flag"
          cp "$bad_err" "$2"
          printf '422'
          return 1
        fi
        printf '204'
        return 0
      }
      if assign_build_to_group 1234567890 b42 "$group" 42 "$_ZAN_TMP" >/dev/null 2>&1; then
        fail "non-retryable 422 ($bad_err) unexpectedly retried to 204"
      fi
    done
  )

  # Test HTTP 3xx and curl exit error rejection in asc_post.
  (
    ASC_TOKEN=self-test status="" http_status=204 mock_curl_exit=0
    curl() { printf '%s' "$http_status"; return "$mock_curl_exit"; }
    status=$(asc_post 'betaGroups/g1/relationships/builds' "$_ZAN_TMP/post.json")
    [ "$status" = 204 ]
    for http_status in 302 307; do
      if status=$(asc_post 'betaGroups/g1/relationships/builds' "$_ZAN_TMP/post.json"); then
        fail "HTTP $http_status unexpectedly accepted"
      fi
      [ "$status" = "$http_status" ]
    done
    http_status=204 mock_curl_exit=18
    if asc_post 'betaGroups/g1/relationships/builds' "$_ZAN_TMP/post.json" >/dev/null; then
      fail "curl exit 18 unexpectedly accepted"
    fi
  )

  # Verify ES256 JWT delegation to ios-testflight-upload.sh --jwt.
  openssl ecparam -name prime256v1 -genkey -noout -out "$_ZAN_TMP/key.pem" >/dev/null 2>&1
  openssl ec -in "$_ZAN_TMP/key.pem" -pubout -out "$_ZAN_TMP/pub.pem" >/dev/null 2>&1
  local jwt
  jwt=$(bash "$D/ios-testflight-upload.sh" --jwt "DISTKEY123" "11111111-2222-3333-4444-555555555555" "$_ZAN_TMP/key.pem")
  python3 - "$jwt" "$_ZAN_TMP/pub.pem" "$_ZAN_TMP/sig.der" <<'PY'
import base64, json, subprocess, sys
jwt, pub_pem, sig_der_path = sys.argv[1:4]
h_b64, p_b64, s_b64 = jwt.split(".")
b64dec = lambda s: base64.urlsafe_b64decode(s + "=" * (-len(s) % 4))
assert json.loads(b64dec(h_b64)) == {"alg": "ES256", "kid": "DISTKEY123", "typ": "JWT"}
raw = b64dec(s_b64)
assert len(raw) == 64
def der_int(b):
    b = b.lstrip(b"\x00") or b"\x00"
    return b"\x02" + bytes([len(b) + (1 if b[0] & 0x80 else 0)]) + (b"\x00" if b[0] & 0x80 else b"") + b
seq = der_int(raw[:32]) + der_int(raw[32:])
open(sig_der_path, "wb").write(b"\x30" + bytes([len(seq)]) + seq)
subprocess.run(["openssl", "dgst", "-sha256", "-verify", pub_pem, "-signature", sig_der_path],
               input=f"{h_b64}.{p_b64}".encode("ascii"), check=True, stdout=subprocess.DEVNULL)
PY

  echo "ios-testflight-distribute: self-test passed (states, group modes, 422 reread, POST status, ES256 JWT)"
}

if [ "${1:-}" = "--self-test" ]; then
  self_test
else
  run_distribute "$@"
fi
