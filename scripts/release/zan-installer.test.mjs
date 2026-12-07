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

  const setOutIdx = lines.findIndex((l) => l.trim() === 'SetOutPath "$INSTDIR\\${APP_SUBDIR}"');
  const fileIdx = lines.findIndex((l) => l.trim() === 'File /r "${STAGEDIR}\\*.*"');
  assert.ok(setOutIdx >= 0, 'Missing SetOutPath "$INSTDIR\\${APP_SUBDIR}" instruction');
  assert.ok(fileIdx > setOutIdx, 'File /r "${STAGEDIR}\\*.*" must come after SetOutPath "$INSTDIR\\${APP_SUBDIR}"');
}

test("zan-installer.nsi has no trailing-backslash comments and sets SetOutPath before File /r", () => {
  const src = fs.readFileSync(nsiPath, "utf8");
  validateNsisScript(src);
});
