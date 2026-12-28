// Zero-dependency SSOT for ZAN_ENGINE_FREEZE syntax: `<reason>` or `<reason>; allow=<pr1>,<pr2>`.
// Shared by ui/scripts/check-pr-budget.sh and scripts/release/release-cut.mjs.

const TRAILING_FREEZE_ALLOW_RE = /(?:^|;)\s*allow\s*=\s*([0-9]+(?:\s*,\s*[0-9]+)*)\s*$/i;

function normalizePrNumber(raw) {
  const s = String(raw ?? "").trim();
  if (!/^[1-9][0-9]*$/.test(s)) {
    throw new Error(`Invalid PR number for ZAN_ENGINE_FREEZE allowlist: ${JSON.stringify(raw)} (expected positive integer)`);
  }
  return s;
}

export function parseEngineFreeze(raw) {
  const trimmed = String(raw || "").trim();
  if (!trimmed) return { raw: "", reason: "", allow: [] };
  const match = TRAILING_FREEZE_ALLOW_RE.exec(trimmed);
  if (!match) {
    return { raw: trimmed, reason: trimmed, allow: [] };
  }
  const reason = trimmed.slice(0, match.index).trim();
  const seen = new Set();
  for (const part of match[1].split(",")) {
    const num = part.trim();
    if (/^[1-9][0-9]*$/.test(num)) seen.add(num);
  }
  const allow = [...seen].sort((a, b) => Number(a) - Number(b));
  return { raw: trimmed, reason, allow };
}

export function formatEngineFreeze(reason, allow = []) {
  const cleanReason = String(reason || "").trim();
  if (!cleanReason) {
    throw new Error("Refusing to format ZAN_ENGINE_FREEZE with empty freeze reason");
  }
  const seen = new Set();
  for (const item of allow || []) {
    seen.add(normalizePrNumber(item));
  }
  const sorted = [...seen].sort((a, b) => Number(a) - Number(b));
  if (sorted.length === 0) return cleanReason;
  return `${cleanReason}; allow=${sorted.join(",")}`;
}

export function updateEngineFreezeAllowlist(currentFreeze, { add = [], remove = [] } = {}) {
  const parsed = parseEngineFreeze(currentFreeze);
  if (!parsed.reason) {
    throw new Error(
      `Refusing to update ZAN_ENGINE_FREEZE allowlist without a base freeze reason (got ${JSON.stringify(String(currentFreeze || ""))})`,
    );
  }
  const next = new Set(parsed.allow);
  for (const num of add || []) next.add(normalizePrNumber(num));
  for (const num of remove || []) next.delete(normalizePrNumber(num));
  return formatEngineFreeze(parsed.reason, [...next]);
}

export function isVersionCutFreeze(currentFreeze, version) {
  const parsed = parseEngineFreeze(currentFreeze);
  const expected = `Cutting Zan ${version} hosts`;
  return parsed.reason === expected;
}
