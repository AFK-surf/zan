#!/usr/bin/env bash
# Static gate: no process-global theme reads or writes in per-surface UI code.
# Every surface (sidebar, overlay, toast, ntp) takes its theme from its own window
# (`dark_by`), so `lg::is_dark()`, `lg::surface()`, `lg::set_dark(...)` and friends are
# forbidden in ui/packages/{shell_ui,zan_shell} outside tests, and every
# `prominent_accent_fill(` call passes `dark=`. A line that must touch the global theme
# says why with a trailing `// theme-global-ok: <reason>`.
#
# Only "nothing matched" passes: a tool that fails (find, grep, awk) fails the gate.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GLOBAL_PAT='lg::is_dark(\(\)|[^_a-zA-Z0-9]|$)|lg::surface\(\)|lg::set_dark\(|lg::accent\(\)|lg::system_accent\(\)|\.focus_ring_theme\(\)|mono_tile_ground\(\)|shell_accent_text\(\)'

LIST="$(mktemp)"
trap 'rm -f "$LIST"' EXIT
find "$ROOT/ui/packages/shell_ui" "$ROOT/ui/packages/zan_shell/src" -maxdepth 1 -name '*.pion' ! -name '*_test.pion' -print > "$LIST"
if [ ! -s "$LIST" ]; then
  echo "ERROR: surface theme audit found no .pion sources to scan under ui/packages/{shell_ui,zan_shell/src}" >&2
  exit 2
fi
FILES=()
while IFS= read -r f; do
  FILES+=("$f")
done < "$LIST"

# `grep` exits 1 for "no match" (fine) and above 1 when it could not scan (not fine).
scan() {
  local rc=0 out
  out="$(grep -nE "$1" "${FILES[@]}")" || rc=$?
  if [ "$rc" -gt 1 ]; then
    echo "ERROR: surface theme audit could not scan its sources (grep exit $rc)" >&2
    exit 2
  fi
  printf '%s\n' "$out"
}
global_raw="$(scan "$GLOBAL_PAT")"
fill_raw="$(scan 'prominent_accent_fill\(')"

# `file:line:text` rows, dropped when the text is a comment line or carries the marker; a
# `prominent_accent_fill(` row is also dropped when it passes `dark=` or defines the function.
global_hits="$(printf '%s\n' "$global_raw" | awk '
  NF == 0 { next }
  { text = $0; sub(/^[^:]*:[0-9]+:/, "", text) }
  text ~ /^[[:space:]]*\/\// || text ~ /theme-global-ok:/ { next }
  { print }')"
fill_hits="$(printf '%s\n' "$fill_raw" | awk '
  NF == 0 { next }
  { text = $0; sub(/^[^:]*:[0-9]+:/, "", text) }
  text ~ /^[[:space:]]*\/\// || text ~ /theme-global-ok:/ { next }
  text ~ /dark=/ || text ~ /^[[:space:]]*(pub )?fn [A-Za-z0-9_:]*prominent_accent_fill\(/ { next }
  { print }')"
hits="$global_hits${global_hits:+${fill_hits:+
}}$fill_hits"
if [ -n "$hits" ]; then
  printf '%s\n' "$hits" | sed "s#^$ROOT/##" >&2
  echo "ERROR: process-global theme use in per-surface UI code (pass the surface's dark_by, or mark the line '// theme-global-ok: <reason>')" >&2
  exit 1
fi
echo "SURFACE_THEME_AUDIT_OK"
