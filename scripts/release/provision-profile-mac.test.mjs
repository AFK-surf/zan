import test from "node:test";
import assert from "node:assert/strict";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import {
  binaryHasLauncherTrampoline,
  buildTouchIdBrowserEntitlements,
  EXPECTED_MACOS_TEAM_ID,
  ICLOUD_PASSKEY_ENTITLEMENT,
  LAUNCHER_TRAMPOLINE_MARKER,
  validateProvisionProfilePlistXml,
} from "./provision-profile-mac.mjs";

function makeProfileXml({
  team = EXPECTED_MACOS_TEAM_ID,
  provisionsAllDevices = true,
  expirationDate = "2030-01-01T00:00:00Z",
  appId = `${EXPECTED_MACOS_TEAM_ID}.surf.afk.zan`,
  keychainGroups = [`${EXPECTED_MACOS_TEAM_ID}.*`],
  hasICloudPasskey = false,
  certBytes = Buffer.from("fake-dev-id-cert-der"),
} = {}) {
  const certB64 = certBytes ? certBytes.toString("base64") : "";
  const groupsXml = keychainGroups.map((g) => `<string>${g}</string>`).join("");
  const certsXml = certBytes ? `<data>${certB64}</data>` : "";
  const icloudXml = hasICloudPasskey
    ? `<key>${ICLOUD_PASSKEY_ENTITLEMENT}</key><true/>`
    : "";
  return `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Name</key>
  <string>Zan Developer ID</string>
  <key>UUID</key>
  <string>00000000-1111-2222-3333-444444444444</string>
  <key>TeamIdentifier</key>
  <array><string>${team}</string></array>
  ${provisionsAllDevices ? "<key>ProvisionsAllDevices</key><true/>" : ""}
  <key>ExpirationDate</key>
  <date>${expirationDate}</date>
  <key>DeveloperCertificates</key>
  <array>${certsXml}</array>
  <key>Entitlements</key>
  <dict>
    <key>com.apple.application-identifier</key>
    <string>${appId}</string>
    <key>keychain-access-groups</key>
    <array>${groupsXml}</array>
    ${icloudXml}
  </dict>
</dict>
</plist>`;
}

test("validateProvisionProfilePlistXml accepts valid Developer ID profile with exact and wildcard groups", () => {
  const certBytes = Buffer.from("afk-dev-id-cert-der-v1");
  const certSha = crypto.createHash("sha256").update(certBytes).digest("hex");
  const wildcardXml = makeProfileXml({
    keychainGroups: [`${EXPECTED_MACOS_TEAM_ID}.*`],
    certBytes,
  });
  const res = validateProvisionProfilePlistXml(wildcardXml, {
    signingCertSha256s: [certSha],
    nowIso: "2026-12-07T00:00:00Z",
  });
  assert.equal(res.appId, `${EXPECTED_MACOS_TEAM_ID}.surf.afk.zan`);
  assert.equal(res.group, `${EXPECTED_MACOS_TEAM_ID}.surf.afk.zan.webauthn`);
  assert.equal(res.name, "Zan Developer ID");

  const exactXml = makeProfileXml({
    keychainGroups: [`${EXPECTED_MACOS_TEAM_ID}.surf.afk.zan.webauthn`],
    hasICloudPasskey: true,
    certBytes,
  });
  const resExact = validateProvisionProfilePlistXml(exactXml, {
    signingCertSha256s: [certSha],
    nowIso: "2026-12-07T00:00:00Z",
  });
  assert.equal(resExact.group, `${EXPECTED_MACOS_TEAM_ID}.surf.afk.zan.webauthn`);
  assert.equal(res.hasICloudPasskey, false);
  assert.equal(resExact.hasICloudPasskey, true);
});

test("validateProvisionProfilePlistXml rejects wrong team, non-Developer-ID, expired, mismatched appId/group/cert", () => {
  const certBytes = Buffer.from("cert-a");
  const otherSha = crypto.createHash("sha256").update(Buffer.from("cert-b")).digest("hex");

  assert.throws(
    () => validateProvisionProfilePlistXml(makeProfileXml(), { expectedTeam: "ZZZZZZZZZZ" }),
    /requires ZAN_MACOS_TEAM_ID=D9AAN3VJK8/,
  );
  assert.throws(
    () => validateProvisionProfilePlistXml(makeProfileXml({ team: "OTHERTEAM1" })),
    /TeamIdentifier/,
  );
  assert.throws(
    () => validateProvisionProfilePlistXml(makeProfileXml({ provisionsAllDevices: false })),
    /ProvisionsAllDevices/,
  );
  assert.throws(
    () =>
      validateProvisionProfilePlistXml(makeProfileXml({ expirationDate: "2025-01-01T00:00:00Z" }), {
        nowIso: "2026-12-07T00:00:00Z",
      }),
    /expired/,
  );
  assert.throws(
    () => validateProvisionProfilePlistXml(makeProfileXml({ appId: `${EXPECTED_MACOS_TEAM_ID}.com.other.app` })),
    /application-identifier/,
  );
  assert.throws(
    () => validateProvisionProfilePlistXml(makeProfileXml({ keychainGroups: [`${EXPECTED_MACOS_TEAM_ID}.other.group`] })),
    /keychain-access-groups/,
  );
  assert.throws(
    () => validateProvisionProfilePlistXml(makeProfileXml({ certBytes }), { signingCertSha256s: [otherSha] }),
    /DeveloperCertificates/,
  );
});

test("binaryHasLauncherTrampoline and buildTouchIdBrowserEntitlements work cleanly", () => {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-profile-test-"));
  try {
    const withMarker = path.join(tmpDir, "Chromium-with");
    const withoutMarker = path.join(tmpDir, "Chromium-without");
    fs.writeFileSync(withMarker, Buffer.concat([Buffer.from([0xca, 0xfe]), Buffer.from(LAUNCHER_TRAMPOLINE_MARKER)]));
    fs.writeFileSync(withoutMarker, Buffer.from([0xca, 0xfe, 0xba, 0xbe]));
    assert.equal(binaryHasLauncherTrampoline(withMarker), true);
    assert.equal(binaryHasLauncherTrampoline(withoutMarker), false);

    const srcEnt = path.join(tmpDir, "base.plist");
    const dstEnt = path.join(tmpDir, "merged.plist");
    fs.writeFileSync(
      srcEnt,
      `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>com.apple.security.cs.allow-jit</key><true/></dict></plist>`,
    );
    buildTouchIdBrowserEntitlements(srcEnt, dstEnt, {
      appId: `${EXPECTED_MACOS_TEAM_ID}.surf.afk.zan`,
      group: `${EXPECTED_MACOS_TEAM_ID}.surf.afk.zan.webauthn`,
    });
    const out = fs.readFileSync(dstEnt, "utf8");
    assert.ok(out.includes("com.apple.application-identifier"));
    assert.ok(out.includes(`${EXPECTED_MACOS_TEAM_ID}.surf.afk.zan.webauthn`));
    assert.ok(out.includes("com.apple.security.cs.allow-jit"));
    assert.ok(!out.includes(ICLOUD_PASSKEY_ENTITLEMENT));

    const dstEntICloud = path.join(tmpDir, "merged-icloud.plist");
    buildTouchIdBrowserEntitlements(srcEnt, dstEntICloud, {
      appId: `${EXPECTED_MACOS_TEAM_ID}.surf.afk.zan`,
      group: `${EXPECTED_MACOS_TEAM_ID}.surf.afk.zan.webauthn`,
      hasICloudPasskey: true,
    });
    const outICloud = fs.readFileSync(dstEntICloud, "utf8");
    assert.ok(outICloud.includes(ICLOUD_PASSKEY_ENTITLEMENT));
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});
