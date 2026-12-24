// Build contracts of the host that live in engine/gn and the overlay (moved here with the node applier's tests).
import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import zlib from "node:zlib";
import { mergeArgs, profileFiles } from "./gen-args.mjs";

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

test("release GN profile enables official PGO/ThinLTO and symbol_level = 1 without changing common.gn", () => {
  const gnDir = path.join(scriptDir, "..", "gn");
  const common = fs.readFileSync(path.join(gnDir, "common.gn"), "utf8");
  assert.match(common, /^is_official_build = false$/m);

  for (const [platform, platformFlag] of [
    ["mac", /^enable_stripping = true$/m],
    ["win", /^enable_separate_renderer_binary = false$/m],
  ]) {
    const plat = fs.readFileSync(path.join(gnDir, `${platform}.gn`), "utf8");
    const profiles = profileFiles("release", platform)
      .filter((f) => fs.existsSync(path.join(gnDir, f)))
      .map((f) => fs.readFileSync(path.join(gnDir, f), "utf8"));
    const merged = mergeArgs(common, plat, profiles);
    assert.match(merged, /^is_official_build = true$/m, `${platform} release must enable is_official_build = true`);
    assert.doesNotMatch(merged, /^is_official_build = false$/m, `${platform} release must override is_official_build`);
    assert.match(merged, /^symbol_level = 1$/m, `${platform} release must set symbol_level = 1`);
    assert.match(merged, platformFlag, `${platform} release must preserve platform flag`);
  }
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

const PNG_SIG = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

function inspectRgbaPngTopLeft(pngBuf) {
  assert.ok(pngBuf.length >= 33, "PNG payload too short");
  assert.equal(pngBuf.subarray(0, 8).equals(PNG_SIG), true, "ICO entry must be PNG-encoded");
  let off = 8;
  let width = 0;
  let height = 0;
  let bitDepth = 0;
  let colorType = -1;
  let interlace = -1;
  const idatChunks = [];
  while (off + 8 <= pngBuf.length) {
    const len = pngBuf.readUInt32BE(off);
    const type = pngBuf.subarray(off + 4, off + 8).toString("ascii");
    const dataStart = off + 8;
    const dataEnd = dataStart + len;
    assert.ok(dataEnd + 4 <= pngBuf.length, `truncated PNG chunk ${type}`);
    const data = pngBuf.subarray(dataStart, dataEnd);
    if (type === "IHDR") {
      assert.equal(len, 13, "IHDR must be 13 bytes");
      width = data.readUInt32BE(0);
      height = data.readUInt32BE(4);
      bitDepth = data[8];
      colorType = data[9];
      interlace = data[12];
    } else if (type === "IDAT") {
      idatChunks.push(data);
    } else if (type === "IEND") {
      break;
    }
    off = dataEnd + 4;
  }
  assert.equal(bitDepth, 8, "PNG must be 8-bit per channel");
  assert.equal(colorType, 6, "PNG must be RGBA (colorType=6)");
  assert.equal(interlace, 0, "PNG must be non-interlaced");
  const raw = zlib.inflateSync(Buffer.concat(idatChunks));
  assert.equal(raw.length, height * (1 + width * 4), "decoded PNG scanlines length mismatch");
  // For pixel (0, 0), left/up/up-left neighbors are all 0, so every PNG filter (0..4) reconstructs directly to raw[1..4].
  assert.ok(raw[0] <= 4, `invalid PNG filter type ${raw[0]}`);
  return { width, height, topLeftAlpha: raw[4] };
}

test("Windows .ico assets stay byte-identical across all 3 copies with 7 transparent RGBA PNG sizes", () => {
  const repoRoot = path.join(scriptDir, "../..");
  const releaseIco = fs.readFileSync(path.join(repoRoot, "scripts/release/zan.ico"));
  const updaterIco = fs.readFileSync(path.join(repoRoot, "updater/pion/res/zan.ico"));
  const engineIco = fs.readFileSync(path.join(repoRoot, "engine/overlay/chrome/app/theme/chromium/win/chromium.ico"));

  assert.equal(updaterIco.equals(releaseIco), true, "updater/pion/res/zan.ico must be byte-identical to scripts/release/zan.ico");
  assert.equal(engineIco.equals(releaseIco), true, "engine chromium.ico overlay must be byte-identical to scripts/release/zan.ico");

  assert.ok(releaseIco.length >= 6, "zan.ico too short for ICONDIR header");
  assert.equal(releaseIco.readUInt16LE(0), 0, "ICONDIR.idReserved must be 0");
  assert.equal(releaseIco.readUInt16LE(2), 1, "ICONDIR.idType must be 1 (ICO)");
  const count = releaseIco.readUInt16LE(4);
  assert.equal(count, 7, "zan.ico must contain 7 icon sizes");

  const sizes = [];
  let entry256 = null;
  for (let i = 0; i < count; i++) {
    const entryOff = 6 + i * 16;
    const width = releaseIco[entryOff] || 256;
    const height = releaseIco[entryOff + 1] || 256;
    const planes = releaseIco.readUInt16LE(entryOff + 4);
    const bitCount = releaseIco.readUInt16LE(entryOff + 6);
    const bytesInRes = releaseIco.readUInt32LE(entryOff + 8);
    const imageOffset = releaseIco.readUInt32LE(entryOff + 12);
    assert.equal(width, height, `ICO entry ${i} must be square`);
    assert.equal(planes, 1, `ICO entry ${i} planes must be 1`);
    assert.equal(bitCount, 32, `ICO entry ${i} must be 32-bit RGBA`);
    assert.ok(imageOffset + bytesInRes <= releaseIco.length, `ICO entry ${i} out of bounds`);
    sizes.push(width);
    const pngInfo = inspectRgbaPngTopLeft(releaseIco.subarray(imageOffset, imageOffset + bytesInRes));
    assert.equal(pngInfo.width, width, `ICO entry ${i} PNG width mismatch`);
    assert.equal(pngInfo.height, height, `ICO entry ${i} PNG height mismatch`);
    assert.equal(pngInfo.topLeftAlpha, 0, `ICO ${width}x${height} top-left pixel must be transparent (alpha=0)`);
    if (width === 256) entry256 = pngInfo;
  }

  assert.deepEqual(sizes, [16, 24, 32, 48, 64, 128, 256], "zan.ico must provide standard 7 sizes");
  assert.ok(entry256, "256x256 PNG entry must exist");
  assert.equal(entry256.topLeftAlpha, 0, "256x256 Windows icon top-left corner must remain transparent (not white-boxed)");
});
