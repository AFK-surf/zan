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

test("apply-patches.mjs contains ZAN_LAUNCHER_TRAMPOLINE_V1 patch for chrome_exe_main_mac.cc", () => {
  assert.ok(applyPatchesSrc.includes('"chrome/app/chrome_exe_main_mac.cc"'));
  assert.ok(applyPatchesSrc.includes('"ZAN_LAUNCHER_TRAMPOLINE_V1"'));
  assert.ok(applyPatchesSrc.includes("#if !defined(HELPER_EXECUTABLE)"));
  assert.ok(applyPatchesSrc.includes('unsetenv("ZAN_LAUNCHER_DONE")'));
  assert.ok(applyPatchesSrc.includes("MaybeExecZanLauncher(argc, argv);"));
  // Guarded before EarlyMallocZoneRegistration so no heap allocation happens before zone setup.
  const maybeIdx = applyPatchesSrc.indexOf("MaybeExecZanLauncher(argc, argv);");
  const zoneIdx = applyPatchesSrc.indexOf("partition_alloc::EarlyMallocZoneRegistration();", maybeIdx);
  assert.ok(maybeIdx > 0 && zoneIdx > maybeIdx);
});
