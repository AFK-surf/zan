import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const nsiPath = path.join(scriptDir, "zan-installer.nsi");

export function validateNsisScript(src) {
  const lines = src.split(/\r?\n/);
  const badCommentLines = [];
  for (let i = 0; i < lines.length; i++) {
    const trimmed = lines[i].trim();
    if ((trimmed.startsWith(";") || trimmed.startsWith("#")) && /\\\s*$/.test(lines[i])) {
      badCommentLines.push({ line: i + 1, text: lines[i] });
    }
  }
  assert.deepEqual(
    badCommentLines,
    [],
    `NSIS treats trailing '\\' on comment lines as a line continuation, swallowing the next instruction: ${JSON.stringify(badCommentLines)}`,
  );

  // Machine install invariants
  assert.ok(src.includes("RequestExecutionLevel admin"), "NSIS installer must require admin elevation");
  assert.ok(src.includes('InstallDir "$PROGRAMFILES64\\${APP_NAME}"'), "NSIS installer must target 64-bit Program Files\\Zan");
  assert.ok(src.includes("SetRegView 64"), "NSIS installer must use 64-bit registry view");
  assert.ok(src.includes("SetShellVarContext all"), "NSIS installer must use all-users shortcuts");
  assert.ok(!/\bHKCU\b/.test(src), "Machine installer must not write HKCU registry keys");
  assert.ok(!src.includes("MUI_FINISHPAGE_RUN"), "Elevated installer must not launch browser from finish page");
  assert.ok(!src.includes("app-*"), "Machine installer must not use wildcard app-* deletion");
  assert.ok(!src.includes(".staging-app-*"), "Machine installer must not use wildcard .staging-app-* deletion");
  assert.ok(src.includes('"$SYSDIR\\icacls.exe"'), "NSIS installer must invoke icacls via absolute $SYSDIR path");
  assert.ok(src.includes("SetDefaultDllDirectories"), "NSIS installer must harden DLL search order");
  assert.ok(src.includes("MoveFileExW"), "NSIS installer must commit .zan-installed atomically");
  assert.ok(src.includes("GetAclInformation") && src.includes("GetAce"), "NSIS installer must inspect binary Win32 ACLs without fixed SDDL truncation");
  assert.ok(!src.includes("ConvertSecurityDescriptorToStringSecurityDescriptorW"), "NSIS installer must not use fixed-length SDDL string parsing");
  assert.ok(!/\*\$[rR]?\d+\(&w/.test(src), "NSIS installer must not fixed-length read wide strings via *$N(&w...) from heap pointers (use kernel32::lstrcpynW)");
  assert.ok(src.includes("kernel32::lstrcpynW("), "NSIS installer must copy ConvertSidToStringSidW pointers with bounded NUL-terminated kernel32::lstrcpynW");
  assert.ok(src.includes("Call un.AssertProtectedTree"), "Uninstaller must validate root & child ACLs/reparse points before mutating machine state");
  assert.ok(src.includes("AssertSafeExistingObject"), "Installer/uninstaller must validate independent per-file ACLs on existing objects");
  assert.ok(src.includes("ZAN_STAGING_MARKER"), "Installer must write staging marker before payload extraction for first-install recovery");
  const uninstSecIdx = src.indexOf('Section "Uninstall"');
  const uninstRmIdx = src.indexOf('RMDir /r "$INSTDIR\\${APP_DIR}"', uninstSecIdx);
  const uninstIcoIdx = src.indexOf('StrCpy $R0 "$INSTDIR\\zan.ico"', uninstSecIdx);
  const uninstRegIdx = src.indexOf('DeleteRegKey HKLM "${UNINSTALL_KEY}"', uninstSecIdx);
  assert.ok(uninstRmIdx > uninstSecIdx && uninstIcoIdx > uninstRmIdx && uninstRegIdx > uninstIcoIdx, "Uninstall must remove Application and root payloads before deleting HKLM Uninstall key");

  const setOutIdx = lines.findIndex((l) => l.trim() === 'SetOutPath "$INSTDIR\\${APP_STAGING}"');
  const fileIdx = lines.findIndex((l) => l.trim() === 'File /r "${STAGEDIR}\\*.*"');
  assert.ok(setOutIdx >= 0, 'Missing SetOutPath "$INSTDIR\\${APP_STAGING}" instruction');
  assert.ok(fileIdx > setOutIdx, 'File /r "${STAGEDIR}\\*.*" must come after SetOutPath "$INSTDIR\\${APP_STAGING}"');
}

test("zan-installer.nsi satisfies machine-install security invariants and sets SetOutPath before File /r", () => {
  const src = fs.readFileSync(nsiPath, "utf8");
  validateNsisScript(src);
  assert.throws(
    () => validateNsisScript(src.replace("kernel32::lstrcpynW(w .r5, p r4, i 128) p .r0", "*$4(&w128 .r5)")),
    /lstrcpynW|fixed-length/,
  );
});
