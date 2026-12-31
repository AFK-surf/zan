#!/usr/bin/env bash
# Validate an App Store/TestFlight distribution provisioning profile, generate minimal entitlements,
# verify Zan.app distribution metadata/assets, sign with an isolated temporary keychain, and package .ipa.
#
# Usage:
#   mobile/scripts/ios-testflight-sign.sh --app DIR --out IPA_PATH [--app-profile FILE] [--p12 FILE]
#   mobile/scripts/ios-testflight-sign.sh --self-test
set -euo pipefail

fail() { echo "ios-testflight-sign: $*" >&2; exit 1; }

user_keychains() {
  security list-keychains -d user | sed -e 's/^[[:space:]]*"//' -e 's/"[[:space:]]*$//'
}

validate_profile() {
  local bid=$1 profile_path=$2 out_ent=$3
  local plist="$T/app.profile.plist"
  security cms -D -k "$KEYCHAIN" -i "$profile_path" -o "$plist" 2>/dev/null \
    || fail "app profile is not a valid CMS-signed plist"

  python3 - "$plist" "$out_ent" "$IOS_TEAM_ID" "$bid" "$IOS_SIGNING_SHA1" <<'PY'
import datetime as dt, hashlib, plistlib, sys

plist_path, out_ent, team_id, bid, signing_sha1 = sys.argv[1:6]
with open(plist_path, "rb") as f:
    prof = plistlib.load(f)

def die(msg):
    sys.stderr.write(f"ios-testflight-sign: {msg}\n")
    sys.exit(1)

teams = prof.get("TeamIdentifier") or []
if not teams or teams[0] != team_id:
    die("profile TeamIdentifier mismatch")

ent = prof.get("Entitlements") or {}
expected_app_id = f"{team_id}.{bid}"
actual_app_id = ent.get("application-identifier")
if actual_app_id != expected_app_id or "*" in (actual_app_id or ""):
    die(f"application-identifier mismatch (got {actual_app_id!r}, expected {expected_app_id!r})")
if ent.get("com.apple.developer.team-identifier") != team_id:
    die("entitlement com.apple.developer.team-identifier mismatch")
if ent.get("get-task-allow") is not False:
    die("profile is not distribution (get-task-allow must be false)")
if ent.get("beta-reports-active") is not True:
    die("profile is not App Store/TestFlight distribution (beta-reports-active must be true)")
if "ProvisionedDevices" in prof:
    die("development/Ad Hoc provisioning profile (ProvisionedDevices) is forbidden for TestFlight")
if "ProvisionsAllDevices" in prof:
    die("enterprise provisioning profile (ProvisionsAllDevices) is forbidden for TestFlight")

exp = prof.get("ExpirationDate")
if not isinstance(exp, dt.datetime):
    die("missing ExpirationDate")
if exp.tzinfo is None:
    exp = exp.replace(tzinfo=dt.timezone.utc)
if exp <= dt.datetime.now(dt.timezone.utc):
    die("profile is expired")

want_sha1 = signing_sha1.lower().replace(":", "")
certs = prof.get("DeveloperCertificates") or []
if not any(isinstance(c, (bytes, bytearray)) and hashlib.sha1(bytes(c)).hexdigest().lower() == want_sha1 for c in certs):
    die("profile DeveloperCertificates do not include IOS_SIGNING_SHA1")

minimal = {
    "application-identifier": expected_app_id,
    "com.apple.developer.team-identifier": team_id,
    "get-task-allow": False,
    "beta-reports-active": True,
}
if ent.get("com.apple.developer.web-browser") is True:
    minimal["com.apple.developer.web-browser"] = True
with open(out_ent, "wb") as f:
    plistlib.dump(minimal, f, fmt=plistlib.FMT_XML, sort_keys=False)
PY
}

verify_app_bundle() {
  local appdir=$1 bid=$2
  [ -f "$appdir/Info.plist" ] || fail "missing $appdir/Info.plist"
  [ -s "$appdir/Assets.car" ] || fail "missing or empty $appdir/Assets.car"
  [ -s "$appdir/PkgInfo" ] || fail "missing or empty $appdir/PkgInfo"

  python3 - "$appdir/Info.plist" "$bid" <<'PY'
import plistlib, re, sys

plist_path, bid = sys.argv[1:3]
with open(plist_path, "rb") as f:
    info = plistlib.load(f)

def die(msg):
    sys.stderr.write(f"ios-testflight-sign: Info.plist {msg}\n")
    sys.exit(1)

if info.get("CFBundleIdentifier") != bid:
    die(f"CFBundleIdentifier mismatch (got {info.get('CFBundleIdentifier')!r}, expected {bid!r})")
for key in ("CFBundleShortVersionString", "CFBundleVersion", "CFBundleIconName"):
    val = info.get(key)
    if not isinstance(val, str) or not val.strip():
        die(f"missing or empty {key}")
if not re.fullmatch(r"[1-9][0-9]*", info["CFBundleVersion"]):
    die(f"CFBundleVersion must be a positive integer (got {info['CFBundleVersion']!r})")
if info.get("DTPlatformName") != "iphoneos":
    die(f"DTPlatformName must be 'iphoneos' (got {info.get('DTPlatformName')!r})")
if info.get("ITSAppUsesNonExemptEncryption") is not False:
    die("ITSAppUsesNonExemptEncryption must be false")
PY
}

sign_bundle() {
  local appdir=$1 keychain=$2 sha1=$3 app_ent=$4
  if [ -d "$appdir/Frameworks" ]; then
    local fw
    for fw in "$appdir"/Frameworks/*; do
      [ -e "$fw" ] || continue
      codesign --force --sign "$sha1" --keychain "$keychain" --generate-entitlement-der "$fw" || fail "codesign failed: $fw"
      codesign --verify --strict "$fw" || fail "codesign --verify failed: $fw"
    done
  fi
  codesign --force --sign "$sha1" --keychain "$keychain" --generate-entitlement-der --entitlements "$app_ent" "$appdir" \
    || fail "codesign failed: $appdir"
  codesign --verify --deep --strict "$appdir" || fail "codesign --verify failed: $appdir"
}

run_sign() {
  local appdir="" out_ipa="" app_profile="" p12_file=""
  while [ $# -gt 0 ]; do
    case "$1" in
      --app) [ $# -ge 2 ] || fail "--app needs a directory"; appdir=$2; shift 2 ;;
      --out) [ $# -ge 2 ] || fail "--out needs a file"; out_ipa=$2; shift 2 ;;
      --app-profile) [ $# -ge 2 ] || fail "--app-profile needs a file"; app_profile=$2; shift 2 ;;
      --p12) [ $# -ge 2 ] || fail "--p12 needs a file"; p12_file=$2; shift 2 ;;
      *) fail "unknown argument: $1" ;;
    esac
  done

  [ -n "$appdir" ] && [ -d "$appdir" ] || fail "--app directory not found: $appdir"
  [ -n "$out_ipa" ] || fail "--out IPA path is required"
  IOS_TEAM_ID=${IOS_TEAM_ID:-D9AAN3VJK8}
  IOS_BUNDLE_ID=${IOS_BUNDLE_ID:-surf.afk.zan}
  [[ ${IOS_SIGNING_SHA1:-} =~ ^[0-9A-Fa-f]{40}$ ]] || fail "IOS_SIGNING_SHA1 must be a 40-hex SHA-1 fingerprint"
  [ -n "${IOS_DISTRIBUTION_P12_PASSWORD:-}" ] || fail "IOS_DISTRIBUTION_P12_PASSWORD is required"

  umask 077
  T=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/zan-ios-sign.XXXXXX")
  KEYCHAIN="$T/signing.keychain-db"
  orig_keychains=()
  search_list_set=0
  cleanup_sign() {
    local rc=$?
    if [ "$search_list_set" = 1 ] &&
      ! security list-keychains -d user -s ${orig_keychains[@]+"${orig_keychains[@]}"} >/dev/null 2>&1; then
      echo "ios-testflight-sign: could not restore the user keychain search list" >&2
      [ "$rc" != 0 ] || rc=1
    fi
    security delete-keychain "$KEYCHAIN" >/dev/null 2>&1 || true
    rm -rf "$T"
    exit "$rc"
  }
  trap cleanup_sign EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM

  if [ -z "$app_profile" ]; then
    [ -n "${IOS_APP_PROFILE_B64:-}" ] || fail "IOS_APP_PROFILE_B64 or --app-profile is required"
    app_profile="$T/app.mobileprovision"
    printf '%s' "$IOS_APP_PROFILE_B64" | base64 --decode > "$app_profile"
  fi
  if [ -z "$p12_file" ]; then
    [ -n "${IOS_DISTRIBUTION_P12_B64:-}" ] || fail "IOS_DISTRIBUTION_P12_B64 or --p12 is required"
    p12_file="$T/cert.p12"
    printf '%s' "$IOS_DISTRIBUTION_P12_B64" | base64 --decode > "$p12_file"
  fi

  user_keychains > "$T/search-list.txt" || fail "could not read the user keychain search list"
  local kc
  while IFS= read -r kc; do
    [ -n "$kc" ] && orig_keychains+=("$kc")
  done < "$T/search-list.txt"

  local kc_pass
  kc_pass=$(openssl rand -hex 32)
  security create-keychain -p "$kc_pass" "$KEYCHAIN"
  security set-keychain-settings -lut 21600 "$KEYCHAIN"
  security unlock-keychain -p "$kc_pass" "$KEYCHAIN"
  search_list_set=1
  security list-keychains -d user -s "$KEYCHAIN" ${orig_keychains[@]+"${orig_keychains[@]}"} \
    || fail "could not add the temporary keychain to the user search list"

  validate_profile "$IOS_BUNDLE_ID" "$app_profile" "$T/app.entitlements"
  verify_app_bundle "$appdir" "$IOS_BUNDLE_ID"

  cp "$app_profile" "$appdir/embedded.mobileprovision"

  security import "$p12_file" -k "$KEYCHAIN" -P "$IOS_DISTRIBUTION_P12_PASSWORD" -f pkcs12 \
    -T /usr/bin/codesign -T /usr/bin/security >/dev/null \
    || fail "security import of the distribution .p12 failed (IOS_DISTRIBUTION_P12_PASSWORD?)"
  security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$kc_pass" "$KEYCHAIN" >/dev/null \
    || fail "security set-key-partition-list found no signing key in the temporary keychain"
  local identities
  if [ "${ZAN_IOS_SIGN_ALLOW_UNTRUSTED:-0}" = 1 ]; then
    identities=$(security find-identity -p codesigning "$KEYCHAIN") \
      || fail "security find-identity failed for temporary keychain"
    grep -iq "$IOS_SIGNING_SHA1" <<< "$identities" \
      || fail "signing identity $IOS_SIGNING_SHA1 not found in temporary keychain"
  else
    identities=$(security find-identity -v -p codesigning "$KEYCHAIN") \
      || fail "security find-identity -v failed for temporary keychain"
    grep -iq "$IOS_SIGNING_SHA1" <<< "$identities" \
      || fail "valid signing identity $IOS_SIGNING_SHA1 not found in temporary keychain"
  fi

  sign_bundle "$appdir" "$KEYCHAIN" "$IOS_SIGNING_SHA1" "$T/app.entitlements"

  mkdir -p "$T/Payload" "$(dirname "$out_ipa")"
  ditto "$appdir" "$T/Payload/Zan.app"
  rm -f "$out_ipa"
  ditto -c -k --sequesterRsrc --keepParent "$T/Payload" "$out_ipa"
  echo "$out_ipa"
}

self_test() {
  [ "$(uname -s)" = Darwin ] || fail "--self-test requires macOS (security, codesign, ditto)"
  local self
  self=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/$(basename "${BASH_SOURCE[0]}")

  umask 077
  T=$(mktemp -d "${TMPDIR:-/tmp}/zan-ios-sign-test.XXXXXX")
  KEYCHAIN="$T/test-cms.keychain-db"
  cleanup_test() {
    local rc=$?
    security delete-keychain "$KEYCHAIN" >/dev/null 2>&1 || true
    rm -rf "$T"
    exit "$rc"
  }
  trap cleanup_test EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM

  user_keychains > "$T/search-before.txt" || fail "could not read the user keychain search list"
  security create-keychain -p test "$KEYCHAIN"
  security unlock-keychain -p test "$KEYCHAIN"

  export IOS_TEAM_ID="T3STTEAM10"
  export IOS_BUNDLE_ID="surf.afk.zan"
  export IOS_DISTRIBUTION_P12_PASSWORD="test-p12-password"

  cat > "$T/ext.cnf" <<'EOF'
[req]
distinguished_name = dn
x509_extensions = v3_codesign
prompt = no
[dn]
CN = Apple Distribution: Test SelfSign (T3STTEAM10)
O = Test
[v3_codesign]
basicConstraints = CA:FALSE
keyUsage = digitalSignature
extendedKeyUsage = codeSigning
EOF
  openssl req -x509 -newkey rsa:2048 -nodes -keyout "$T/key.pem" -out "$T/cert.pem" \
    -days 7 -config "$T/ext.cnf" >/dev/null 2>&1
  openssl x509 -in "$T/cert.pem" -outform DER -out "$T/cert.der"
  openssl pkcs12 -export -legacy -inkey "$T/key.pem" -in "$T/cert.pem" -out "$T/cert.p12" \
    -passout "pass:$IOS_DISTRIBUTION_P12_PASSWORD" 2>/dev/null || \
    openssl pkcs12 -export -macalg sha1 -certpbe PBE-SHA1-3DES -keypbe PBE-SHA1-3DES \
      -inkey "$T/key.pem" -in "$T/cert.pem" -out "$T/cert.p12" -passout "pass:$IOS_DISTRIBUTION_P12_PASSWORD" 2>/dev/null || \
    openssl pkcs12 -export -inkey "$T/key.pem" -in "$T/cert.pem" -out "$T/cert.p12" \
      -passout "pass:$IOS_DISTRIBUTION_P12_PASSWORD" || fail "openssl pkcs12 -export failed"

  IOS_SIGNING_SHA1=$(openssl x509 -inform DER -in "$T/cert.der" -noout -fingerprint -sha1 | cut -d= -f2 | tr -d ':' | tr 'a-f' 'A-F')
  export IOS_SIGNING_SHA1

  make_profile() {
    local out_mp=$1 mode=$2
    python3 - "$T/cert.der" "$T/$mode.plist" "$IOS_TEAM_ID" "$IOS_BUNDLE_ID" "$mode" <<'PY'
import datetime as dt, plistlib, sys

cert_der_path, out_plist, team, bid, mode = sys.argv[1:6]
with open(cert_der_path, "rb") as f:
    cert_der = f.read()
now = dt.datetime.now(dt.timezone.utc)
exp = now - dt.timedelta(days=1) if mode == "expired" else now + dt.timedelta(days=30)
ent = {
    "application-identifier": f"{team}.{bid}",
    "com.apple.developer.team-identifier": team,
    "get-task-allow": False,
    "beta-reports-active": True,
    "keychain-access-groups": [f"{team}.*"],
}
prof = {"TeamIdentifier": [team], "ExpirationDate": exp, "DeveloperCertificates": [cert_der], "Entitlements": ent}

if mode == "web_browser": ent["com.apple.developer.web-browser"] = True
elif mode == "wildcard": ent["application-identifier"] = f"{team}.*"
elif mode == "wrong_team": prof["TeamIdentifier"] = ["WR0NGTEAM1"]
elif mode == "wrong_ent_team": ent["com.apple.developer.team-identifier"] = "WR0NGTEAM1"
elif mode == "dev_get_task": ent["get-task-allow"] = True
elif mode == "no_beta": ent["beta-reports-active"] = False
elif mode == "device_profile": prof["ProvisionedDevices"] = ["00008110-000000000000001E"]
elif mode == "enterprise_profile": prof["ProvisionsAllDevices"] = True
elif mode == "wrong_cert": prof["DeveloperCertificates"] = [b"not-a-matching-cert"]

with open(out_plist, "wb") as f:
    plistlib.dump(prof, f, fmt=plistlib.FMT_XML, sort_keys=False)
PY
    openssl cms -sign -in "$T/$mode.plist" -signer "$T/cert.pem" -inkey "$T/key.pem" \
      -nodetach -binary -outform DER -out "$out_mp" >/dev/null 2>&1
  }

  make_profile "$T/app.mobileprovision" app
  make_profile "$T/app-browser.mobileprovision" web_browser
  validate_profile "$IOS_BUNDLE_ID" "$T/app.mobileprovision" "$T/app.entitlements"
  validate_profile "$IOS_BUNDLE_ID" "$T/app-browser.mobileprovision" "$T/app-browser.entitlements"

  python3 - "$T/app.entitlements" "$T/app-browser.entitlements" "$IOS_TEAM_ID" "$IOS_BUNDLE_ID" <<'PY'
import plistlib, sys
p_base, p_wb, team, bid = sys.argv[1:5]
base = plistlib.load(open(p_base, "rb"))
wb = plistlib.load(open(p_wb, "rb"))
want = {
    "application-identifier": f"{team}.{bid}",
    "com.apple.developer.team-identifier": team,
    "get-task-allow": False,
    "beta-reports-active": True,
}
assert base == want, base
assert wb == {**want, "com.apple.developer.web-browser": True}, wb
PY

  for bad in wildcard wrong_team wrong_ent_team dev_get_task no_beta device_profile enterprise_profile expired wrong_cert; do
    make_profile "$T/bad-$bad.mobileprovision" "$bad"
    if (validate_profile "$IOS_BUNDLE_ID" "$T/bad-$bad.mobileprovision" "$T/bad-$bad.entitlements") >/dev/null 2>&1; then
      fail "negative profile test $bad unexpectedly passed"
    fi
  done

  # Build minimal dummy Zan.app + Frameworks/Dummy.framework to test real keychain + codesign + ipa.
  local dummy_app="$T/Zan.app"
  local dummy_fw="$dummy_app/Frameworks/Dummy.framework"
  mkdir -p "$dummy_app" "$dummy_fw"
  printf 'int main(void) { return 0; }\n' > "$T/main.c"
  printf 'void dummy_fn(void) {}\n' > "$T/dummy.c"
  local sdk_flags=(-arch arm64)
  if sdk_path=$(xcrun --sdk iphoneos --show-sdk-path 2>/dev/null); then
    sdk_flags=(-target arm64-apple-ios16.0 -isysroot "$sdk_path")
  fi
  xcrun clang "${sdk_flags[@]}" -dynamiclib -install_name "@rpath/Dummy.framework/Dummy" "$T/dummy.c" -o "$dummy_fw/Dummy"
  xcrun clang "${sdk_flags[@]}" "$T/main.c" -o "$dummy_app/Zan"
  printf 'APPL????' > "$dummy_app/PkgInfo"
  printf 'FAKECAR' > "$dummy_app/Assets.car"

  python3 - "$dummy_app/Info.plist" "$dummy_fw/Info.plist" "$IOS_BUNDLE_ID" <<'PY'
import plistlib, sys
app_p, fw_p, bid = sys.argv[1:4]
plistlib.dump({
    "CFBundleIdentifier": bid,
    "CFBundleExecutable": "Zan",
    "CFBundleShortVersionString": "0.1.0",
    "CFBundleVersion": "42",
    "CFBundlePackageType": "APPL",
    "CFBundleIconName": "Zan",
    "DTPlatformName": "iphoneos",
    "ITSAppUsesNonExemptEncryption": False,
}, open(app_p, "wb"), fmt=plistlib.FMT_XML)
plistlib.dump({
    "CFBundleIdentifier": f"{bid}.dummy",
    "CFBundleExecutable": "Dummy",
    "CFBundlePackageType": "FMWK",
}, open(fw_p, "wb"), fmt=plistlib.FMT_XML)
PY

  # Negative bundle check: missing Assets.car rejected
  mv "$dummy_app/Assets.car" "$T/Assets.car.bak"
  if (verify_app_bundle "$dummy_app" "$IOS_BUNDLE_ID") >/dev/null 2>&1; then
    fail "missing Assets.car unexpectedly passed verify_app_bundle"
  fi
  mv "$T/Assets.car.bak" "$dummy_app/Assets.car"

  ZAN_IOS_SIGN_ALLOW_UNTRUSTED=1 bash "$self" --app "$dummy_app" --out "$T/Zan-test.ipa" \
    --app-profile "$T/app.mobileprovision" --p12 "$T/cert.p12" >/dev/null \
    || fail "real keychain signing run failed"
  [ -s "$T/Zan-test.ipa" ] || fail "missing output .ipa"
  unzip -Z1 "$T/Zan-test.ipa" > "$T/ipa-list.txt"
  grep -Fxq 'Payload/Zan.app/embedded.mobileprovision' "$T/ipa-list.txt" || fail "ipa missing embedded.mobileprovision"
  grep -Fxq 'Payload/Zan.app/Assets.car' "$T/ipa-list.txt" || fail "ipa missing Assets.car"
  grep -Fxq 'Payload/Zan.app/PkgInfo' "$T/ipa-list.txt" || fail "ipa missing PkgInfo"

  # Fake security + codesign stub to verify search-list read/restore failure paths without touching host list.
  mkdir -p "$T/fakebin" "$T/fake-tmp"
  cat > "$T/fakebin/security" <<'SH'
#!/bin/sh
case "$1 $*" in
  "list-keychains "*" -s"*)
    if [ "$FAKE_SECURITY_MODE" = read-fails ]; then
      : > "$FAKE_SECURITY_DIR/wrote-search-list"
      exit 0
    fi
    if [ "$FAKE_SECURITY_MODE" = restore-fails ]; then
      case "$*" in
        *signing.keychain-db*) exit 0 ;;
        *) exit 9 ;;
      esac
    fi
    exit 0 ;;
  "list-keychains "*)
    [ "$FAKE_SECURITY_MODE" = read-fails ] || { echo '    "/Library/Keychains/fake-login.keychain-db"'; exit 0; }
    printf '    "/Library/Keychains/half'
    exit 7 ;;
esac
exec /usr/bin/security "$@"
SH
  printf '#!/bin/sh\nexit 0\n' > "$T/fakebin/codesign"
  chmod +x "$T/fakebin/security" "$T/fakebin/codesign"
  local mode
  for mode in read-fails restore-fails; do
    rm -f "$T/fakebin/wrote-search-list" "$T/Zan-fake.ipa" "$T/fake-stderr.txt"
    if FAKE_SECURITY_DIR="$T/fakebin" FAKE_SECURITY_MODE=$mode \
      PATH="$T/fakebin:$PATH" RUNNER_TEMP="$T/fake-tmp" ZAN_IOS_SIGN_ALLOW_UNTRUSTED=1 \
      bash "$self" --app "$dummy_app" --out "$T/Zan-fake.ipa" --app-profile "$T/app.mobileprovision" \
      --p12 "$T/cert.p12" >/dev/null 2>"$T/fake-stderr.txt"; then
      fail "signing with fake security ($mode) unexpectedly succeeded"
    fi
    [ -z "$(ls -A "$T/fake-tmp")" ] || fail "temporary directory left behind ($mode)"
    if [ "$mode" = read-fails ]; then
      [ ! -e "$T/fakebin/wrote-search-list" ] || fail "unreadable search list was written back"
    else
      grep -Fq "could not restore the user keychain search list" "$T/fake-stderr.txt" \
        || fail "restore failure path did not report search list restore error"
      [ -s "$T/Zan-fake.ipa" ] || fail "restore failure path did not produce IPA before failing restore"
    fi
  done

  user_keychains > "$T/search-after.txt"
  cmp -s "$T/search-before.txt" "$T/search-after.txt" || fail "user keychain search list not restored after self-test"
  echo "ios-testflight-sign: self-test passed (profile validation, minimal entitlements, keychain codesign, search list restore/failure paths, ipa)"
}

if [ "${1:-}" = "--self-test" ]; then
  self_test
else
  run_sign "$@"
fi
