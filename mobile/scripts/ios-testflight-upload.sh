#!/usr/bin/env bash
# App Store Connect API preflight + xcrun altool upload for Zan iOS TestFlight.
#
# Usage:
#   mobile/scripts/ios-testflight-upload.sh [--platform IOS] --ipa PATH
#   mobile/scripts/ios-testflight-upload.sh --jwt KEY_ID ISSUER_ID P8_PATH
#   mobile/scripts/ios-testflight-upload.sh --self-test
set -euo pipefail

fail() { echo "ios-testflight-upload: $*" >&2; exit 1; }

make_asc_jwt() {
  local key_id=$1 issuer_id=$2 p8_path=$3
  python3 - "$key_id" "$issuer_id" "$p8_path" <<'PY'
import base64, json, subprocess, sys, time

kid, iss, p8 = sys.argv[1:4]
b64url = lambda data: base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")
now = int(time.time())
header = b64url(json.dumps({"alg": "ES256", "kid": kid, "typ": "JWT"}, separators=(",", ":")).encode())
payload = b64url(json.dumps({"iss": iss, "iat": now, "exp": now + 600, "aud": "appstoreconnect-v1"}, separators=(",", ":")).encode())
sig_der = subprocess.check_output(["openssl", "dgst", "-sha256", "-sign", p8], input=f"{header}.{payload}".encode("ascii"))

if len(sig_der) < 8 or sig_der[0] != 0x30:
    raise ValueError("invalid DER ECDSA signature")
idx = 2 + (sig_der[1] & 0x7F if sig_der[1] & 0x80 else 0)
if sig_der[idx] != 0x02:
    raise ValueError("missing r INTEGER")
r_len = sig_der[idx + 1]
r = sig_der[idx + 2 : idx + 2 + r_len].lstrip(b"\x00")
idx += 2 + r_len
if sig_der[idx] != 0x02:
    raise ValueError("missing s INTEGER")
s_len = sig_der[idx + 1]
s = sig_der[idx + 2 : idx + 2 + s_len].lstrip(b"\x00")
if len(r) > 32 or len(s) > 32:
    raise ValueError("ECDSA component exceeds 32 bytes")
raw_sig = r.rjust(32, b"\x00") + s.rjust(32, b"\x00")
print(f"{header}.{payload}.{b64url(raw_sig)}")
PY
}

validate_asc_preflight() {
  local app_json=$1 builds_json=$2 app_id=$3 bundle_id=$4 release_build=$5
  python3 - "$app_json" "$builds_json" "$app_id" "$bundle_id" "$release_build" <<'PY'
import json, re, sys

app_p, builds_p, app_id, bundle_id, release_build_s = sys.argv[1:6]
release_tuple = (int(release_build_s),)
ver_re = re.compile(r"[0-9]+(?:\.[0-9]+)*")

def cmp_ver(a, b):
    n = max(len(a), len(b))
    aa = a + (0,) * (n - len(a))
    bb = b + (0,) * (n - len(b))
    return (aa > bb) - (aa < bb)

with open(app_p, "r", encoding="utf-8") as f:
    data = (json.load(f).get("data") or {})
attrs = data.get("attributes") or {}
if data.get("type") != "apps" or data.get("id") != app_id or attrs.get("bundleId") != bundle_id:
    sys.stderr.write(f"ios-testflight-upload: ASC app/bundle mismatch (got id={data.get('id')!r}, bundleId={attrs.get('bundleId')!r})\n")
    sys.exit(1)

with open(builds_p, "r", encoding="utf-8") as f:
    items = json.load(f).get("data")
if not isinstance(items, list):
    sys.stderr.write("ios-testflight-upload: invalid ASC builds response\n")
    sys.exit(1)

max_existing = None
max_existing_str = ""
for item in items:
    if not isinstance(item, dict) or not isinstance(item.get("attributes"), dict):
        sys.stderr.write("ios-testflight-upload: invalid ASC build item\n")
        sys.exit(1)
    raw_ver = item["attributes"].get("version")
    if not isinstance(raw_ver, str) or not ver_re.fullmatch(raw_ver):
        sys.stderr.write(f"ios-testflight-upload: unsupported non-ASCII-numeric ASC build version {raw_ver!r}\n")
        sys.exit(1)
    ver = raw_ver
    ver_tuple = tuple(int(part) for part in ver.split("."))
    if cmp_ver(release_tuple, ver_tuple) == 0:
        sys.stderr.write(f"ios-testflight-upload: build {release_build_s} already exists on App Store Connect (existing {ver})\n")
        sys.exit(1)
    if max_existing is None or cmp_ver(ver_tuple, max_existing) > 0:
        max_existing = ver_tuple
        max_existing_str = ver

if max_existing is not None and cmp_ver(release_tuple, max_existing) <= 0:
    sys.stderr.write(f"ios-testflight-upload: build {release_build_s} must be strictly greater than existing max build {max_existing_str}\n")
    sys.exit(1)
PY
}

asc_get_url() {
  local token=$1 url=$2
  case "$url" in
    https://api.appstoreconnect.apple.com/*) ;;
    *) fail "refusing non-App-Store-Connect URL: $url" ;;
  esac
  curl --fail --silent --show-error --globoff --max-time 60 \
    -H "Authorization: Bearer $token" "$url"
}

asc_get() {
  asc_get_url "$1" "https://api.appstoreconnect.apple.com/v1/$2"
}

fetch_all_builds() {
  local token=$1 app_id=$2 out_json=$3
  local max_pages=${ASC_MAX_BUILD_PAGES:-50}
  local url="https://api.appstoreconnect.apple.com/v1/builds?filter[app]=$app_id&filter[preReleaseVersion.platform]=IOS&limit=200"
  local page=0 page_dir rc=0
  if [ -n "${_ZAN_TMP:-}" ] && [ -d "$_ZAN_TMP" ]; then
    page_dir=$(mktemp -d "$_ZAN_TMP/asc-pages.XXXXXX")
  else
    page_dir=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/zan-ios-pages.XXXXXX")
  fi

  while [ -n "$url" ]; do
    page=$((page + 1))
    if [ "$page" -gt "$max_pages" ]; then
      rm -rf "$page_dir"
      fail "ASC builds pagination exceeded maximum of $max_pages pages"
    fi
    local page_file="$page_dir/page-${page}.json"
    if ! asc_get_url "$token" "$url" > "$page_file"; then
      rm -rf "$page_dir"
      fail "failed to fetch ASC builds page $page"
    fi
    if ! url=$(python3 - "$page_file" <<'PY'
import json, sys
try:
    doc = json.load(open(sys.argv[1], "r", encoding="utf-8"))
except (OSError, ValueError) as exc:
    sys.stderr.write(f"ios-testflight-upload: invalid JSON in ASC builds page: {exc}\n")
    sys.exit(1)
if not isinstance(doc, dict) or not isinstance(doc.get("data"), list):
    sys.stderr.write("ios-testflight-upload: ASC builds page missing list 'data'\n")
    sys.exit(1)
if "links" in doc and doc["links"] is not None:
    if not isinstance(doc["links"], dict):
        sys.stderr.write(f"ios-testflight-upload: ASC builds page has non-object 'links': {type(doc['links']).__name__}\n")
        sys.exit(1)
    nxt = doc["links"].get("next")
else:
    nxt = None
if nxt is None or nxt == "":
    print("")
elif isinstance(nxt, str) and nxt.startswith("https://api.appstoreconnect.apple.com/"):
    print(nxt)
else:
    sys.stderr.write(f"ios-testflight-upload: refusing invalid or off-origin links.next: {nxt!r}\n")
    sys.exit(1)
PY
    ); then
      rm -rf "$page_dir"
      return 1
    fi
  done

  if python3 - "$page_dir" "$page" "$out_json" <<'PY'
import json, os, sys
page_dir, page_count_s, out_json = sys.argv[1:4]
page_count = int(page_count_s)
if page_count < 1:
    sys.stderr.write("ios-testflight-upload: no ASC builds pages fetched\n")
    sys.exit(1)
merged = []
seen_ids = set()
expected_total = None
for i in range(1, page_count + 1):
    p = os.path.join(page_dir, f"page-{i}.json")
    with open(p, "r", encoding="utf-8") as f:
        doc = json.load(f)
    if not isinstance(doc, dict) or not isinstance(doc.get("data"), list):
        sys.stderr.write(f"ios-testflight-upload: invalid ASC builds page {i}\n")
        sys.exit(1)
    if "meta" in doc and doc["meta"] is not None:
        meta = doc["meta"]
        if not isinstance(meta, dict):
            sys.stderr.write(f"ios-testflight-upload: ASC builds page {i} has non-object 'meta'\n")
            sys.exit(1)
        if "paging" in meta and meta["paging"] is not None:
            paging = meta["paging"]
            if not isinstance(paging, dict):
                sys.stderr.write(f"ios-testflight-upload: ASC builds page {i} has non-object 'meta.paging'\n")
                sys.exit(1)
            if "total" in paging and paging["total"] is not None:
                total = paging["total"]
                if isinstance(total, bool) or not isinstance(total, int) or total < 0:
                    sys.stderr.write(f"ios-testflight-upload: ASC builds page {i} has invalid 'meta.paging.total': {total!r}\n")
                    sys.exit(1)
                expected_total = total if expected_total is None else max(expected_total, total)
    for item in doc["data"]:
        if not isinstance(item, dict):
            sys.stderr.write(f"ios-testflight-upload: ASC builds page {i} contains non-object item\n")
            sys.exit(1)
        bid = item.get("id")
        if not isinstance(bid, str) or bid.strip() == "":
            sys.stderr.write(f"ios-testflight-upload: ASC builds page {i} item missing non-empty string 'id'\n")
            sys.exit(1)
        if bid in seen_ids:
            sys.stderr.write(f"ios-testflight-upload: duplicate ASC build id {bid!r} across pagination\n")
            sys.exit(1)
        seen_ids.add(bid)
        merged.append(item)
if expected_total is not None and len(seen_ids) < expected_total:
    sys.stderr.write(f"ios-testflight-upload: incomplete ASC builds pagination (fetched {len(seen_ids)} unique builds, expected at least {expected_total})\n")
    sys.exit(1)
with open(out_json, "w", encoding="utf-8") as f:
    json.dump({"data": merged}, f)
PY
  then
    rc=0
  else
    rc=$?
  fi
  rm -rf "$page_dir"
  return "$rc"
}

run_upload() {
  local platform="IOS" archive=""
  while [ $# -gt 0 ]; do
    case "$1" in
      --platform) [ $# -ge 2 ] || fail "--platform needs a value"; platform=$2; shift 2 ;;
      --ipa) [ $# -ge 2 ] || fail "--ipa needs a file path"; archive=$2; shift 2 ;;
      *) fail "unknown argument: $1" ;;
    esac
  done
  [ "$platform" = IOS ] || fail "only --platform IOS is supported (got '$platform')"
  [ -n "$archive" ] && [ -f "$archive" ] || fail "IPA file not found: $archive"
  [[ ${ASC_KEY_ID:-} =~ ^[A-Z0-9]{10}$ ]] || fail "invalid ASC_KEY_ID"
  [ -n "${ASC_ISSUER_ID:-}" ] || fail "ASC_ISSUER_ID is required"
  [ -n "${ASC_PRIVATE_KEY_B64:-}" ] || fail "ASC_PRIVATE_KEY_B64 is required"
  [[ ${ASC_APP_ID:-} =~ ^[1-9][0-9]+$ ]] || fail "ASC_APP_ID must be numeric"
  ASC_BUNDLE_ID=${ASC_BUNDLE_ID:-surf.afk.zan}
  [[ ${RELEASE_BUILD:-} =~ ^[1-9][0-9]*$ ]] || fail "RELEASE_BUILD must be a positive integer"

  umask 077
  _ZAN_TMP=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/zan-ios-upload.XXXXXX")
  trap 'rm -rf "$_ZAN_TMP"' EXIT INT TERM
  export API_PRIVATE_KEYS_DIR="$_ZAN_TMP/private_keys"
  mkdir -p "$API_PRIVATE_KEYS_DIR"
  local p8="$API_PRIVATE_KEYS_DIR/AuthKey_${ASC_KEY_ID}.p8"
  printf '%s' "$ASC_PRIVATE_KEY_B64" | base64 --decode > "$p8"

  local token
  token=$(make_asc_jwt "$ASC_KEY_ID" "$ASC_ISSUER_ID" "$p8")
  asc_get "$token" "apps/$ASC_APP_ID" > "$_ZAN_TMP/app.json"
  fetch_all_builds "$token" "$ASC_APP_ID" "$_ZAN_TMP/builds.json"
  validate_asc_preflight "$_ZAN_TMP/app.json" "$_ZAN_TMP/builds.json" "$ASC_APP_ID" "$ASC_BUNDLE_ID" "$RELEASE_BUILD"

  xcrun altool --help > "$_ZAN_TMP/altool-help.txt" 2>&1
  if grep -q -- '--api-key ' "$_ZAN_TMP/altool-help.txt"; then
    xcrun altool --upload-app -f "$archive" --api-key "$ASC_KEY_ID" --api-issuer "$ASC_ISSUER_ID"
  elif grep -q -- '--apiKey' "$_ZAN_TMP/altool-help.txt"; then
    xcrun altool --upload-app --file "$archive" --type ios --apiKey "$ASC_KEY_ID" --apiIssuer "$ASC_ISSUER_ID"
  else
    fail "unsupported xcrun altool authentication syntax"
  fi
  echo "Upload accepted for IOS $ASC_BUNDLE_ID ($ASC_APP_ID): build $RELEASE_BUILD"
}

self_test() {
  _ZAN_TMP=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/zan-ios-upload-test.XXXXXX")
  trap 'rm -rf "$_ZAN_TMP"' EXIT INT TERM

  openssl ecparam -name prime256v1 -genkey -noout -out "$_ZAN_TMP/key.pem" >/dev/null 2>&1
  openssl ec -in "$_ZAN_TMP/key.pem" -pubout -out "$_ZAN_TMP/pub.pem" >/dev/null 2>&1

  local jwt
  jwt=$(make_asc_jwt "TESTKEY123" "11111111-2222-3333-4444-555555555555" "$_ZAN_TMP/key.pem")
  python3 - "$jwt" "$_ZAN_TMP/pub.pem" "$_ZAN_TMP/sig.der" <<'PY'
import base64, json, subprocess, sys

jwt, pub_pem, sig_der_path = sys.argv[1:4]
h_b64, p_b64, s_b64 = jwt.split(".")
b64dec = lambda s: base64.urlsafe_b64decode(s + "=" * (-len(s) % 4))
assert json.loads(b64dec(h_b64)) == {"alg": "ES256", "kid": "TESTKEY123", "typ": "JWT"}
payload = json.loads(b64dec(p_b64))
assert payload["iss"] == "11111111-2222-3333-4444-555555555555"
assert payload["aud"] == "appstoreconnect-v1"
assert payload["exp"] - payload["iat"] == 600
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

  printf '{"data":{"type":"apps","id":"1234567890","attributes":{"bundleId":"surf.afk.zan"}}}\n' > "$_ZAN_TMP/app-ok.json"
  printf '{"data":{"type":"apps","id":"1234567890","attributes":{"bundleId":"surf.afk.other"}}}\n' > "$_ZAN_TMP/app-bad.json"
  printf '{"data":[{"type":"builds","id":"b1","attributes":{"version":"40"}},{"type":"builds","id":"b2","attributes":{"version":"41"}}]}\n' > "$_ZAN_TMP/builds.json"

  validate_asc_preflight "$_ZAN_TMP/app-ok.json" "$_ZAN_TMP/builds.json" "1234567890" "surf.afk.zan" "42"
  if validate_asc_preflight "$_ZAN_TMP/app-bad.json" "$_ZAN_TMP/builds.json" "1234567890" "surf.afk.zan" "42" >/dev/null 2>&1; then
    fail "mismatched bundleId unexpectedly passed"
  fi
  if validate_asc_preflight "$_ZAN_TMP/app-ok.json" "$_ZAN_TMP/builds.json" "1234567890" "surf.afk.zan" "41" >/dev/null 2>&1; then
    fail "duplicate build unexpectedly passed"
  fi
  if validate_asc_preflight "$_ZAN_TMP/app-ok.json" "$_ZAN_TMP/builds.json" "1234567890" "surf.afk.zan" "39" >/dev/null 2>&1; then
    fail "non-monotonic build unexpectedly passed"
  fi

  # Dotted and invalid remote CFBundleVersion checks.
  printf '{"data":[{"type":"builds","id":"bd1","attributes":{"version":"301.1.2"}}]}\n' > "$_ZAN_TMP/builds-dotted.json"
  printf '{"data":[{"type":"builds","id":"bd2","attributes":{"version":"301.0"}}]}\n' > "$_ZAN_TMP/builds-dotted-eq.json"
  printf '{"data":[{"type":"builds","id":"bi1","attributes":{"version":"301-rc1"}}]}\n' > "$_ZAN_TMP/builds-invalid.json"
  if validate_asc_preflight "$_ZAN_TMP/app-ok.json" "$_ZAN_TMP/builds-dotted.json" "1234567890" "surf.afk.zan" "250" >/dev/null 2>&1; then
    fail "build 250 (<= dotted 301.1.2) unexpectedly passed"
  fi
  if validate_asc_preflight "$_ZAN_TMP/app-ok.json" "$_ZAN_TMP/builds-dotted.json" "1234567890" "surf.afk.zan" "301" >/dev/null 2>&1; then
    fail "build 301 (<= dotted 301.1.2) unexpectedly passed"
  fi
  validate_asc_preflight "$_ZAN_TMP/app-ok.json" "$_ZAN_TMP/builds-dotted.json" "1234567890" "surf.afk.zan" "302"
  if validate_asc_preflight "$_ZAN_TMP/app-ok.json" "$_ZAN_TMP/builds-dotted-eq.json" "1234567890" "surf.afk.zan" "301" >/dev/null 2>&1; then
    fail "build 301 (equivalent to 301.0) unexpectedly passed"
  fi
  if validate_asc_preflight "$_ZAN_TMP/app-ok.json" "$_ZAN_TMP/builds-invalid.json" "1234567890" "surf.afk.zan" "999" >/dev/null 2>&1; then
    fail "non-numeric remote build version 301-rc1 unexpectedly accepted"
  fi
  printf '{"data":[{"type":"builds","id":"bi2","attributes":{"version":301.5}}]}\n' > "$_ZAN_TMP/builds-num.json"
  printf '{"data":[{"type":"builds","id":"bi3","attributes":{"version":"\\uff13\\uff10\\uff11"}}]}\n' > "$_ZAN_TMP/builds-fullwidth.json"
  printf '{"data":[{"type":"builds","id":"bi4","attributes":{"version":" 301 "}}]}\n' > "$_ZAN_TMP/builds-spaced.json"
  for bad_ver_json in "$_ZAN_TMP/builds-num.json" "$_ZAN_TMP/builds-fullwidth.json" "$_ZAN_TMP/builds-spaced.json"; do
    if validate_asc_preflight "$_ZAN_TMP/app-ok.json" "$bad_ver_json" "1234567890" "surf.afk.zan" "999" >/dev/null 2>&1; then
      fail "non-strict ASCII string version ($bad_ver_json) unexpectedly accepted"
    fi
  done

  # Multi-page pagination self-test: page 1 has 1..200 + links.next, page 2 has 301.
  # Also exercises bracketed RUNNER_TEMP path, malformed links, meta.paging.total mismatch,
  # and temp-dir cleanup when output parent dir does not exist.
  python3 - "$_ZAN_TMP/page1.json" "$_ZAN_TMP/page2.json" "$_ZAN_TMP/page-evil.json" \
    "$_ZAN_TMP/page-links-list.json" "$_ZAN_TMP/page-links-str.json" "$_ZAN_TMP/page-short-total.json" <<'PY'
import json, sys
p1, p2, pe, pl, ps, pt = sys.argv[1:7]
items1 = [{"type": "builds", "id": f"b{i}", "attributes": {"version": str(i)}} for i in range(1, 201)]
json.dump({"data": items1, "links": {"next": "https://api.appstoreconnect.apple.com/v1/builds?cursor=page2"}, "meta": {"paging": {"total": 201}}}, open(p1, "w"))
json.dump({"data": [{"type": "builds", "id": "b301", "attributes": {"version": "301"}}], "links": {}, "meta": {"paging": {"total": 201}}}, open(p2, "w"))
json.dump({"data": items1, "links": {"next": "https://evil.example/v1/builds?cursor=bad"}}, open(pe, "w"))
json.dump({"data": items1, "links": []}, open(pl, "w"))
json.dump({"data": items1, "links": "bad"}, open(ps, "w"))
json.dump({"data": items1, "links": {}, "meta": {"paging": {"total": 201}}}, open(pt, "w"))
PY
  local bracket_tmp="$_ZAN_TMP/runner[1]"
  mkdir -p "$bracket_tmp"
  (
    local root_tmp="$_ZAN_TMP"
    unset _ZAN_TMP
    RUNNER_TEMP="$bracket_tmp"
    asc_get_url() {
      case "$2" in
        'https://api.appstoreconnect.apple.com/v1/builds?filter[app]=1234567890&filter[preReleaseVersion.platform]=IOS&limit=200')
          cat "$root_tmp/page1.json" ;;
        'https://api.appstoreconnect.apple.com/v1/builds?cursor=page2')
          cat "$root_tmp/page2.json" ;;
        *) return 1 ;;
      esac
    }
    fetch_all_builds token 1234567890 "$root_tmp/merged.json"
    if validate_asc_preflight "$root_tmp/app-ok.json" "$root_tmp/merged.json" 1234567890 surf.afk.zan 250 >/dev/null 2>&1; then
      fail "build 250 (<= page-2 max 301) unexpectedly passed"
    fi
    if validate_asc_preflight "$root_tmp/app-ok.json" "$root_tmp/merged.json" 1234567890 surf.afk.zan 301 >/dev/null 2>&1; then
      fail "duplicate page-2 build 301 unexpectedly passed"
    fi
    validate_asc_preflight "$root_tmp/app-ok.json" "$root_tmp/merged.json" 1234567890 surf.afk.zan 302
  )
  (
    asc_get_url() { cat "$_ZAN_TMP/page-evil.json"; }
    if (fetch_all_builds token 1234567890 "$_ZAN_TMP/evil-out.json") >/dev/null 2>&1; then
      fail "off-origin links.next unexpectedly accepted"
    fi
  )
  (
    asc_get_url() { cat "$_ZAN_TMP/page-links-list.json"; }
    if (fetch_all_builds token 1234567890 "$_ZAN_TMP/links-list-out.json") >/dev/null 2>&1; then
      fail "malformed links: [] unexpectedly accepted"
    fi
  )
  (
    asc_get_url() { cat "$_ZAN_TMP/page-links-str.json"; }
    if (fetch_all_builds token 1234567890 "$_ZAN_TMP/links-str-out.json") >/dev/null 2>&1; then
      fail "malformed links: string unexpectedly accepted"
    fi
  )
  (
    asc_get_url() { cat "$_ZAN_TMP/page-short-total.json"; }
    if (fetch_all_builds token 1234567890 "$_ZAN_TMP/short-total-out.json") >/dev/null 2>&1; then
      fail "truncated meta.paging.total unexpectedly accepted"
    fi
  )
  # Duplicate build id across overlapping pages must fail even when raw count == meta.paging.total.
  printf '{"data":[{"type":"builds","id":"b1","attributes":{"version":"200"}}],"links":{"next":"https://api.appstoreconnect.apple.com/v1/builds?cursor=dup2"},"meta":{"paging":{"total":2}}}\n' > "$_ZAN_TMP/page-dup1.json"
  printf '{"data":[{"type":"builds","id":"b1","attributes":{"version":"200"}}],"links":{},"meta":{"paging":{"total":2}}}\n' > "$_ZAN_TMP/page-dup2.json"
  (
    asc_get_url() {
      case "$2" in
        *limit=200) cat "$_ZAN_TMP/page-dup1.json" ;;
        *cursor=dup2) cat "$_ZAN_TMP/page-dup2.json" ;;
        *) return 1 ;;
      esac
    }
    if (fetch_all_builds token 1234567890 "$_ZAN_TMP/dup-id-out.json") >/dev/null 2>&1; then
      fail "duplicate build id across pages unexpectedly accepted"
    fi
  )
  (
    asc_get_url() {
      case "$2" in
        *limit=200) cat "$_ZAN_TMP/page1.json" ;;
        *) return 1 ;;
      esac
    }
    if (fetch_all_builds token 1234567890 "$_ZAN_TMP/fail-out.json") >/dev/null 2>&1; then
      fail "page-2 fetch failure unexpectedly accepted"
    fi
  )
  # Non-existent output parent dir must fail on write and leave zero page temp dirs behind.
  printf '{"data":[{"type":"builds","id":"b1","attributes":{"version":"1"}}],"links":{}}\n' > "$_ZAN_TMP/page-single.json"
  local cleanup_tmp="$_ZAN_TMP/cleanup-check"
  mkdir -p "$cleanup_tmp"
  (
    local root_tmp="$_ZAN_TMP"
    unset _ZAN_TMP
    RUNNER_TEMP="$cleanup_tmp"
    asc_get_url() { cat "$root_tmp/page-single.json"; }
    if fetch_all_builds token 1234567890 "$root_tmp/no-such-dir/out.json" >/dev/null 2>&1; then
      fail "non-existent output parent dir unexpectedly succeeded"
    fi
  )
  python3 - "$cleanup_tmp" "$_ZAN_TMP" <<'PY'
import os, sys
cleanup_tmp, zan_tmp = sys.argv[1:3]
leaks = [n for n in os.listdir(cleanup_tmp) if n.startswith(("zan-ios-pages.", "asc-pages."))]
leaks += [n for n in os.listdir(zan_tmp) if n.startswith(("zan-ios-pages.", "asc-pages."))]
if leaks:
    sys.stderr.write(f"ios-testflight-upload: leaked page temp dirs: {leaks!r}\n")
    sys.exit(1)
PY

  echo "ios-testflight-upload: self-test passed (ES256 JWT + paginated iOS ASC preflight)"
}

case "${1:-}" in
  --self-test) self_test ;;
  --jwt)
    [ $# -eq 4 ] || fail "usage: ios-testflight-upload.sh --jwt KEY_ID ISSUER_ID P8_PATH"
    make_asc_jwt "$2" "$3" "$4"
    ;;
  *) run_upload "$@" ;;
esac
