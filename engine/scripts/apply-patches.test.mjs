import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const applyPatchesSrc = fs.readFileSync(path.join(scriptDir, "apply-patches.mjs"), "utf8");

test("apply-patches.mjs contains macOS Zan Safe Storage Keychain rename patch", () => {
  assert.ok(applyPatchesSrc.includes('"components/os_crypt/common/keychain_password_mac.mm"'));
  assert.ok(applyPatchesSrc.includes('"ZAN_MAC_KEYCHAIN_SERVICE_NAME"'));
  assert.ok(
    applyPatchesSrc.includes(
      'const char kDefaultServiceName[] = "Chromium Safe Storage";\\nconst char kDefaultAccountName[] = "Chromium";',
    ),
  );
  assert.ok(
    applyPatchesSrc.includes(
      'const char kDefaultServiceName[] = "Zan Safe Storage";  // ZAN_MAC_KEYCHAIN_SERVICE_NAME\\nconst char kDefaultAccountName[] = "Zan";',
    ),
  );
});

test("apply-patches.mjs contains pure-C ZAN_LAUNCHER_TRAMPOLINE_V1 patch for chrome_exe_main_mac.c", () => {
  assert.ok(applyPatchesSrc.includes('"chrome/app/chrome_exe_main_mac.c"'));
  assert.ok(applyPatchesSrc.includes('"ZAN_LAUNCHER_TRAMPOLINE_V1"'));
  assert.ok(applyPatchesSrc.includes("#if !defined(HELPER_EXECUTABLE)"));
  assert.ok(applyPatchesSrc.includes("static void MaybeExecZanLauncher("));
  assert.ok(applyPatchesSrc.includes('unsetenv("ZAN_LAUNCHER_DONE")'));
  assert.ok(applyPatchesSrc.includes('unsetenv("ZAN_UPDATE_APPLIED")'));
  const maybeIdx = applyPatchesSrc.indexOf("MaybeExecZanLauncher(argc, argv);");
  const chromeMainIdx = applyPatchesSrc.indexOf("int rv = ChromeMain(argc, argv);", maybeIdx);
  assert.ok(maybeIdx > 0 && chromeMainIdx > maybeIdx);
});

test("apply-patches.mjs contains Arc Inset Frame and Windows compact topbar V3 keyboard/touch patches", () => {
  assert.ok(applyPatchesSrc.includes('"chrome/browser/ui/views/frame/multi_contents_view.cc"'));
  assert.ok(applyPatchesSrc.includes('"ZAN_ARC_INSET_FRAME_V1"'));
  assert.ok(applyPatchesSrc.includes("gfx::Insets::TLBR(zan_top_inset, 6, 6, 6)"));
  assert.ok(applyPatchesSrc.includes("kZanInsetCorners{10.0f}"));
  assert.ok(applyPatchesSrc.includes('"ZAN_COMPACT_TOPBAR_WIN_V3"'));
  assert.ok(applyPatchesSrc.includes("ui::EventType::kTouchPressed"));
  assert.ok(applyPatchesSrc.includes("ui::VKEY_T"));
});
