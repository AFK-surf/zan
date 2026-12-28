#!/bin/sh
# Self-test of .github/scripts/ci-prune-caches.sh against a fake `gh` that, like the Actions cache API, answers a
# `key=` listing with every main entry whose key starts with it (runs on any OS, no network):
#   1. 5 entries listed out of order, keep 2       -> deletes the 3 oldest by created_at, never the 2 newest
#   2. as many entries as keep                     -> no DELETE
#   3. zan-win-, zan-win-ui- and macOS keys mixed  -> each prefix prunes only its own keys, other toolchain ids
#                                                     untouched
#   4. GITHUB_REF of a pull request / --dry-run /  -> lists main, prints "would delete", sends no DELETE
#      PRUNE_DRY_RUN=1 on main
#   5. fewer than 4 s left before the deadline     -> no `gh` call at all
#   6. listing fails / hangs                       -> exit 0, next prefix still pruned; a hang is cut at the call cap
#   7. a DELETE fails                              -> exit 0, the other deletes still sent
#   8. keep 0, short or non-key-safe prefix, bad   -> exit 0, nothing listed or deleted
#      args
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/test-ci-prune-caches.XXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir "$work/bin"
cat > "$work/bin/gh" <<'FAKE'
#!/bin/sh
echo "$*" >> "$FAKE_DIR/calls"
case "$*" in
  *"-X DELETE"*)
    eval "last=\${$#}"; id=${last##*/}
    case " ${FAKE_DELETE_FAIL:-} " in *" $id "*) echo "HTTP 500" >&2; exit 1 ;; esac
    exit 0 ;;
esac
k=
for a in "$@"; do
  case "$a" in *"&key="*) k=${a#*&key=}; k=${k%%&*} ;; esac
done
case " ${FAKE_LIST_FAIL:-} " in *" $k "*) echo "HTTP 502: Bad Gateway" >&2; exit 1 ;; esac
case " ${FAKE_LIST_HANG:-} " in *" $k "*) exec sleep 30 ;; esac
# Lines are "<created_at> <id> <size> <key>"; the API filters by key prefix.
[ -f "$FAKE_DIR/caches" ] && awk -v k="$k" 'index($4, k) == 1' "$FAKE_DIR/caches"
exit 0
FAKE
chmod +x "$work/bin/gh"
PATH="$work/bin:$PATH"
FAKE_DIR=$work
GITHUB_REPOSITORY=example/repo
export PATH FAKE_DIR GITHUB_REPOSITORY

fail() { echo "test-ci-prune-caches: FAIL: $*" >&2; [ -f "$work/out" ] && cat "$work/out" >&2; exit 1; }
reset() {
  rm -f "$work/calls" "$work/out" "$work/caches"
  : > "$work/calls"
  GITHUB_REF=refs/heads/main PRUNE_DRY_RUN=0 PRUNE_CALL_TIMEOUT=8 FAKE_LIST_FAIL='' FAKE_LIST_HANG='' FAKE_DELETE_FAIL=''
  export GITHUB_REF PRUNE_DRY_RUN PRUNE_CALL_TIMEOUT FAKE_LIST_FAIL FAKE_LIST_HANG FAKE_DELETE_FAIL
}
run() {
  rc=0
  ${PRUNE_SH:-sh} "$here/ci-prune-caches.sh" "$@" > "$work/out" 2>&1 || rc=$?
  [ "$rc" -eq 0 ] || fail "exit $rc for: $*"
}
deletes() { grep -c -- '-X DELETE' "$work/calls" || true; }
deleted_ids() { grep -- '-X DELETE' "$work/calls" | sed 's|.*/||' | sort -n | tr '\n' ' '; }
later=$(( $(date +%s) + 120 ))
TC=clang-version-20.1.8-msvc14.44.35207-sdk10.0.26100.0
W=zan-win-pion-cas-v2-$TC-
U=zan-win-ui-pion-cas-v2-$TC-
M=zan-macos-ui-pion-cas-v2-Apple-clang-version-17.0.0-clang-1700.0.13.5-sdk15.5-

# 1. keep 2 of 5, listed out of order.
reset
cat > "$work/caches" <<EOF
2026-12-07T23:18:05Z 11 400000000 ${W}a
2026-12-08T05:16:02Z 15 462000000 ${W}e
2026-12-06T10:00:00Z 10 300000000 ${W}z
2026-12-08T00:48:18Z 14 410000000 ${W}d
2026-12-07T23:51:07Z 12 379000000 ${W}b
EOF
run "$later" 2 "$W"
[ "$(deleted_ids)" = "10 11 12 " ] || fail "keep-2: deleted '$(deleted_ids)', want '10 11 12 '"
grep -q "Pruned 1029 MB" "$work/out" || fail "keep-2: summary"

# 2. exactly keep entries.
reset
printf '%s\n' "2026-12-08T05:16:02Z 15 1 ${W}e" "2026-12-08T00:48:18Z 14 1 ${W}d" > "$work/caches"
run "$later" 2 "$W"
[ "$(deletes)" = 0 ] || fail "at-keep: $(deletes) deletes"

# 3. the three job prefixes and a second toolchain id share one cache listing.
reset
cat > "$work/caches" <<EOF
2026-12-09T03:00:00Z 21 1 ${W}c
2026-12-09T02:00:00Z 22 1 ${W}b
2026-12-09T01:00:00Z 23 1 ${W}a
2026-12-09T03:30:00Z 31 1 ${U}c
2026-12-09T02:30:00Z 32 1 ${U}b
2026-12-09T01:30:00Z 33 1 ${U}a
2026-12-09T00:30:00Z 34 1 ${U}0
2026-12-09T04:00:00Z 41 1 ${M}b
2026-12-09T00:00:00Z 42 1 ${M}a
2026-12-01T00:00:00Z 51 1 zan-win-ui-pion-cas-v2-clang-version-19.1.0-msvc14.40-sdk10.0.22621.0-old
2026-12-01T00:00:00Z 52 1 zan-win-pion-cas-v2-clang-version-19.1.0-msvc14.40-sdk10.0.22621.0-old
EOF
run "$later" 2 "$W"
[ "$(deleted_ids)" = "23 " ] || fail "zan-win prefix: deleted '$(deleted_ids)', want '23 '"
: > "$work/calls"
run "$later" 2 "$U"
[ "$(deleted_ids)" = "33 34 " ] || fail "zan-win-ui prefix: deleted '$(deleted_ids)', want '33 34 '"
: > "$work/calls"
run "$later" 2 "$M"
[ "$(deletes)" = 0 ] || fail "macOS prefix: deleted '$(deleted_ids)'"

# Reach snapshots roll separately from the CAS and from other platforms.
for prefix in "zan-win-reach-v1-$TC-" "zan-macos-reach-v1-$TC-"; do
  reset
  cat > "$work/caches" <<EOF
2026-12-09T03:00:00Z 61 1 ${prefix}a
2026-12-09T02:00:00Z 62 1 ${prefix}b
2026-12-09T01:00:00Z 63 1 ${prefix}c
2026-12-09T00:00:00Z 64 1 ${U}old
EOF
  run "$later" 2 "$prefix"
  [ "$(deleted_ids)" = "63 " ] || fail "$prefix keep-2: $(deleted_ids)"
done

# 4. dry runs: pull request ref, --dry-run, PRUNE_DRY_RUN=1.
for mode in pr flag env; do
  reset
  printf '%s\n' "2026-12-08T05:16:02Z 15 1 ${W}e" "2026-12-08T00:48:18Z 14 1 ${W}d" \
    "2026-12-07T00:00:00Z 13 1 ${W}c" > "$work/caches"
  case "$mode" in
    pr) GITHUB_REF=refs/pull/7/merge; run "$later" 2 "$W" ;;
    flag) run --dry-run "$later" 2 "$W" ;;
    env) PRUNE_DRY_RUN=1; run "$later" 2 "$W" ;;
  esac
  [ "$(deletes)" = 0 ] || fail "dry-run ($mode): $(deletes) deletes"
  grep -q "would delete 13 " "$work/out" || fail "dry-run ($mode): no 'would delete 13'"
  grep -q "ref=refs/heads/main" "$work/calls" || fail "dry-run ($mode): did not list main caches"
done

# 5. deadline already too close.
reset
printf '%s\n' "2026-12-08T05:16:02Z 15 1 ${W}e" "2026-12-08T00:48:18Z 14 1 ${W}d" \
  "2026-12-07T00:00:00Z 13 1 ${W}c" > "$work/caches"
run "$(( $(date +%s) + 3 ))" 2 "$W"
[ ! -s "$work/calls" ] || fail "deadline: gh was called: $(cat "$work/calls")"
grep -q "Cache prune stopped" "$work/out" || fail "deadline: no notice"

# 6. a failing or hanging listing does not stop the next prefix.
reset
printf '%s\n' "2026-12-08T05:16:02Z 25 1 ${M}e" "2026-12-08T00:48:18Z 24 1 ${M}d" \
  "2026-12-07T00:00:00Z 23 1 ${M}c" > "$work/caches"
FAKE_LIST_FAIL=$W
run "$later" 2 "$W" "$M"
grep -q "listing $W failed: HTTP 502" "$work/out" || fail "list-fail: no warning"
[ "$(deleted_ids)" = "23 " ] || fail "list-fail: deleted '$(deleted_ids)', want '23 '"

reset
printf '%s\n' "2026-12-08T05:16:02Z 25 1 ${M}e" "2026-12-08T00:48:18Z 24 1 ${M}d" \
  "2026-12-07T00:00:00Z 23 1 ${M}c" > "$work/caches"
FAKE_LIST_HANG=$W PRUNE_CALL_TIMEOUT=1
t0=$(date +%s)
run "$later" 2 "$W" "$M"
[ $(( $(date +%s) - t0 )) -le 5 ] || fail "hang: took $(( $(date +%s) - t0 ))s with a 1 s call cap"
[ "$(deleted_ids)" = "23 " ] || fail "hang: deleted '$(deleted_ids)', want '23 '"

# 7. one failing DELETE.
reset
cat > "$work/caches" <<EOF
2026-12-08T05:16:02Z 15 1 ${W}e
2026-12-08T00:48:18Z 14 1 ${W}d
2026-12-07T00:00:00Z 13 1 ${W}c
2026-12-06T00:00:00Z 12 1 ${W}b
EOF
FAKE_DELETE_FAIL=13
run "$later" 2 "$W"
[ "$(deleted_ids)" = "12 13 " ] || fail "delete-fail: sent '$(deleted_ids)', want '12 13 '"
grep -q "could not delete 13" "$work/out" || fail "delete-fail: no message"

# 8. guards.
reset
printf '%s\n' "2026-12-08T05:16:02Z 15 1 ${W}e" "2026-12-07T00:00:00Z 13 1 ${W}c" > "$work/caches"
run "$later" 0 "$W"
run "$later" 1 ""
run "$later" 1 zan-
run "$later" 1 "zan-win-pion-cas-v2-&ref=x"
run "$later" 1 "zan win pion"
run "$later" x "$W"
run "soon" 1 "$W"
run "$later" 1
run --dry-run
[ ! -s "$work/calls" ] || fail "guards: gh was called: $(cat "$work/calls")"

# Exercise the native-process timeout path on Linux with the same fake gh.
if [ "$(uname -s)" = Linux ]; then
  reset
  printf '%s\n' "2026-12-08T05:16:02Z 25 1 ${M}e" > "$work/caches"
  FAKE_LIST_HANG=$W PRUNE_CALL_TIMEOUT=1
  OS=Windows_NT run --dry-run "$later" 2 "$W" "$M"
  grep -q "gh timed out after 1s" "$work/out" || fail "native timeout not reported"
  grep -q "$M: 1 on refs/heads/main" "$work/out" || fail "native second listing"
fi

echo "test-ci-prune-caches: passed"
