import crypto from "node:crypto";
import fs from "node:fs";
import { execFileSync } from "node:child_process";

/**
 * Must match the Team ID compiled into Chromium's `chrome_web_authentication_delegate.cc`
 * (`kKeychainAccessGroup = "D9AAN3VJK8.surf.afk.zan.webauthn"`).
 */
export const EXPECTED_MACOS_TEAM_ID = "D9AAN3VJK8";
export const EXPECTED_MACOS_BUNDLE_ID = "surf.afk.zan";
export const EXPECTED_WEBAUTHN_KEYCHAIN_GROUP = `${EXPECTED_MACOS_TEAM_ID}.${EXPECTED_MACOS_BUNDLE_ID}.webauthn`;
export const ICLOUD_PASSKEY_ENTITLEMENT = "com.apple.developer.web-browser.public-key-credential";
export const LAUNCHER_TRAMPOLINE_MARKER = "ZAN_LAUNCHER_TRAMPOLINE_V1";

export function binaryHasLauncherTrampoline(binaryPath) {
  if (!fs.existsSync(binaryPath)) return false;
  return fs.readFileSync(binaryPath).includes(Buffer.from(LAUNCHER_TRAMPOLINE_MARKER, "ascii"));
}

/**
 * Decodes the CMS envelope of an Apple `.provisionprofile` into its XML plist payload.
 * Note: `security cms -D` extracts the payload; Apple root-certificate trust is enforced
 * by macOS AMFI during the post-sign launch smoke check.
 */
export function decodeProvisionProfileCms(profilePath) {
  return execFileSync("/usr/bin/security", ["cms", "-D", "-i", profilePath], {
    encoding: "utf8",
  });
}

/**
 * Returns lowercase hex SHA-256 digests of all certificate DER payloads matching `signIdentity`
 * in `signKeychain` (or the default keychain search list).
 */
export function getSigningIdentityCertSha256s(signIdentity, signKeychain = "") {
  if (!signIdentity || signIdentity === "-") return [];
  const args = ["find-certificate", "-a", "-c", signIdentity, "-p"];
  if (signKeychain) args.push(signKeychain);
  let pemBundle = "";
  try {
    pemBundle = execFileSync("/usr/bin/security", args, {
      encoding: "utf8",
      stdio: ["ignore", "pipe", "ignore"],
    });
  } catch {
    return [];
  }
  const matches = pemBundle.match(/-----BEGIN CERTIFICATE-----[\s\S]*?-----END CERTIFICATE-----/g) || [];
  return matches.map((pem) => {
    const b64 = pem
      .replace(/-----BEGIN CERTIFICATE-----/, "")
      .replace(/-----END CERTIFICATE-----/, "")
      .replace(/\s+/g, "");
    return crypto.createHash("sha256").update(Buffer.from(b64, "base64")).digest("hex");
  });
}

/**
 * Validates a decoded Apple macOS Developer ID provisioning profile XML plist against
 * Zan's compiled Touch ID WebAuthn constraints.
 */
export function validateProvisionProfilePlistXml(
  plistXml,
  {
    expectedTeam = EXPECTED_MACOS_TEAM_ID,
    expectedBundleId = EXPECTED_MACOS_BUNDLE_ID,
    signingCertSha256s = [],
    nowIso = "",
  } = {},
) {
  if (expectedTeam !== EXPECTED_MACOS_TEAM_ID) {
    throw new Error(
      `Touch ID signing requires ZAN_MACOS_TEAM_ID=${EXPECTED_MACOS_TEAM_ID} (matches compiled kKeychainAccessGroup), got "${expectedTeam}"`,
    );
  }
  const expectedAppId = `${expectedTeam}.${expectedBundleId}`;
  const expectedGroup = `${expectedTeam}.${expectedBundleId}.webauthn`;
  const verifiedJson = execFileSync(
    "python3",
    [
      "-c",
      `
import datetime, hashlib, json, plistlib, sys
expected_team, expected_app_id, expected_group, cert_shas_json, now_iso = sys.argv[1:6]
expected_cert_shas = set(json.loads(cert_shas_json))
data = plistlib.loads(sys.stdin.buffer.read())

teams = [str(t) for t in (data.get("TeamIdentifier") or [])]
if expected_team not in teams:
    raise SystemExit(f"Provisioning profile TeamIdentifier {teams!r} does not contain {expected_team}")

if data.get("ProvisionsAllDevices") is not True:
    raise SystemExit("Provisioning profile must be a macOS Developer ID profile with ProvisionsAllDevices=true")

exp = data.get("ExpirationDate")
if not isinstance(exp, datetime.datetime):
    raise SystemExit("Provisioning profile is missing ExpirationDate")
now = datetime.datetime.fromisoformat(now_iso.replace("Z", "+00:00")) if now_iso else datetime.datetime.now(datetime.timezone.utc)
exp_utc = exp if exp.tzinfo else exp.replace(tzinfo=datetime.timezone.utc)
if exp_utc <= now:
    raise SystemExit(f"Provisioning profile expired at {exp_utc.isoformat()}")

ent = data.get("Entitlements") or {}
app_id = str(ent.get("com.apple.application-identifier") or "")
if app_id not in (expected_app_id, f"{expected_team}.*"):
    raise SystemExit(f"Provisioning profile application-identifier {app_id!r} does not match {expected_app_id}")

groups = [str(g) for g in (ent.get("keychain-access-groups") or [])]
def matches(pat, target):
    return pat == target or (pat.endswith(".*") and target.startswith(pat[:-1]))
if not any(matches(g, expected_group) for g in groups):
    raise SystemExit(f"Provisioning profile keychain-access-groups {groups!r} does not allow {expected_group}")

raw_certs = data.get("DeveloperCertificates") or []
profile_cert_shas = []
for cert in raw_certs:
    if isinstance(cert, (bytes, bytearray)):
        profile_cert_shas.append(hashlib.sha256(bytes(cert)).hexdigest())
if not profile_cert_shas:
    raise SystemExit("Provisioning profile contains no DeveloperCertificates")
if expected_cert_shas and not (expected_cert_shas & set(profile_cert_shas)):
    raise SystemExit("Provisioning profile DeveloperCertificates do not include the active Developer ID signing certificate")

has_icloud_passkey = ent.get("com.apple.developer.web-browser.public-key-credential") is True

print(json.dumps({
    "appId": expected_app_id,
    "group": expected_group,
    "hasICloudPasskey": has_icloud_passkey,
    "name": str(data.get("Name") or ""),
    "uuid": str(data.get("UUID") or ""),
    "expirationDate": exp_utc.isoformat(),
    "developerCertSha256s": profile_cert_shas,
}))
`,
      expectedTeam,
      expectedAppId,
      expectedGroup,
      JSON.stringify(signingCertSha256s),
      nowIso,
    ],
    { input: plistXml, encoding: "utf8", stdio: ["pipe", "pipe", "pipe"] },
  ).trim();
  return JSON.parse(verifiedJson);
}

export function buildTouchIdBrowserEntitlements(
  srcEntitlementsPath,
  dstEntitlementsPath,
  { appId, group, hasICloudPasskey = false },
) {
  execFileSync(
    "python3",
    [
      "-c",
      `
import plistlib, sys
src, dst, app_id, group, icloud_flag = sys.argv[1:6]
with open(src, "rb") as f:
    ent = plistlib.load(f)
ent["com.apple.application-identifier"] = app_id
ent["keychain-access-groups"] = [group]
if icloud_flag == "1":
    ent["com.apple.developer.web-browser.public-key-credential"] = True
with open(dst, "wb") as f:
    plistlib.dump(ent, f, fmt=plistlib.FMT_XML)
`,
      srcEntitlementsPath,
      dstEntitlementsPath,
      appId,
      group,
      hasICloudPasskey ? "1" : "0",
    ],
    { stdio: "inherit" },
  );
  if (process.platform === "darwin") {
    execFileSync("/usr/bin/plutil", ["-lint", dstEntitlementsPath], { stdio: "ignore" });
  }
}
