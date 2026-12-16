// Build contracts of the host that live in engine/gn and the overlay (moved here with the node applier's tests).
import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));

test("Zan builds exclude Chromium's field trial testing config", () => {
  const common = fs.readFileSync(path.join(scriptDir, "../gn/common.gn"), "utf8");
  assert.match(common, /^disable_fieldtrial_testing_config = true$/m);
});

test("Windows ships one renderer: win.gn turns off the separate chrome_renderer.dll", () => {
  const gnDir = path.join(scriptDir, "..", "gn");
  assert.match(fs.readFileSync(path.join(gnDir, "win.gn"), "utf8"), /^enable_separate_renderer_binary = false$/m);
  // The argument only exists for Windows targets' packaging; macOS and the shared args leave it alone.
  for (const f of ["mac.gn", "common.gn"]) {
    assert.ok(!fs.readFileSync(path.join(gnDir, f), "utf8").includes("enable_separate_renderer_binary"));
  }
});

test("macOS framework is stripped: mac.gn turns stripping on for the non-official build", () => {
  const gnDir = path.join(scriptDir, "..", "gn");
  assert.match(fs.readFileSync(path.join(gnDir, "mac.gn"), "utf8"), /^enable_stripping = true$/m);
  assert.match(fs.readFileSync(path.join(gnDir, "common.gn"), "utf8"), /^is_official_build = false$/m);
});

test("Windows branding overlay: win.gn selects a placeholder-free Zan BRANDING and chromium.ico is the Zan icon", () => {
  const engineDir = path.join(scriptDir, "..");
  const winGn = fs.readFileSync(path.join(engineDir, "gn/win.gn"), "utf8");
  const brandingRel = winGn.match(/^branding_file_path = "\/\/([^"]+)"$/m)?.[1];
  assert.ok(brandingRel, "win.gn must set branding_file_path");
  // macOS keeps upstream branding: its bundle, framework and helper names derive from PRODUCT_FULLNAME.
  assert.ok(!fs.readFileSync(path.join(engineDir, "gn/mac.gn"), "utf8").includes("branding_file_path"));
  assert.ok(!fs.readFileSync(path.join(engineDir, "gn/common.gn"), "utf8").includes("branding_file_path"));

  const branding = Object.fromEntries(
    fs.readFileSync(path.join(engineDir, "overlay", brandingRel), "utf8").trimEnd().split("\n").map((l) => l.split(/=(.*)/s).slice(0, 2)),
  );
  // Same key set as upstream chrome/app/theme/chromium/BRANDING (templates substitute every key).
  assert.deepEqual(Object.keys(branding), [
    "COMPANY_FULLNAME", "COMPANY_SHORTNAME", "PRODUCT_FULLNAME", "PRODUCT_SHORTNAME",
    "PRODUCT_INSTALLER_FULLNAME", "PRODUCT_INSTALLER_SHORTNAME", "COPYRIGHT",
    "MAC_BUNDLE_ID", "MAC_CREATOR_CODE", "MAC_TEAM_ID",
  ]);
  assert.equal(branding.PRODUCT_FULLNAME, "Zan");
  assert.equal(branding.PRODUCT_SHORTNAME, "Zan");
  assert.equal(branding.COMPANY_FULLNAME, "AFK-surf");
  // Non-official builds read LASTCHANGE.dummy, which defines no LASTCHANGE_YEAR: upstream's
  // "Copyright @LASTCHANGE_YEAR@ ..." shipped verbatim in chrome.exe. No placeholders allowed.
  for (const [k, v] of Object.entries(branding)) {
    assert.ok(!v.includes("@"), `${k} must not contain an unsubstituted @PLACEHOLDER@: ${v}`);
  }
  assert.ok(branding.COPYRIGHT.includes("The Chromium Authors"));

  // chrome_exe.rc / chrome_dll.rc embed theme\chromium\win\chromium.ico as IDR_MAINFRAME (exe, window and taskbar icon).
  assert.ok(
    fs.readFileSync(path.join(engineDir, "overlay/chrome/app/theme/chromium/win/chromium.ico"))
      .equals(fs.readFileSync(path.join(scriptDir, "../../scripts/release/zan.ico"))),
    "engine chromium.ico overlay must stay byte-identical to scripts/release/zan.ico",
  );
});
