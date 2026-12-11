#!/usr/bin/env bash
# Unit tests for .github/scripts/verify-reuse-run-sha.sh and .github/workflows/release.yml reuse invariants.
set -euo pipefail

HERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
ROOT="$(CDPATH= cd -- "${HERE}/../.." && pwd)"
SCRIPT="${HERE}/verify-reuse-run-sha.sh"
RELEASE_YML="${ROOT}/.github/workflows/release.yml"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/test-verify-reuse-run-sha.XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

REPO="${WORK}/repo"
mkdir -p "${REPO}"
git -C "${REPO}" init -q -b main
git -C "${REPO}" config user.name "Test"
git -C "${REPO}" config user.email "test@example.com"

# Commit C1: release 0.4.7 with engine 159.0.1
cat > "${REPO}/engine-manifest.json" <<'JSON'
{"appVersion":"0.4.7","engineVersion":"159.0.1"}
JSON
git -C "${REPO}" add engine-manifest.json
git -C "${REPO}" commit -q -m "release 0.4.7"
C1="$(git -C "${REPO}" rev-parse HEAD)"

# Commit C2 (on main, child of C1): next version 0.4.8 with bumped engine 159.0.2
cat > "${REPO}/engine-manifest.json" <<'JSON'
{"appVersion":"0.4.8","engineVersion":"159.0.2"}
JSON
git -C "${REPO}" add engine-manifest.json
git -C "${REPO}" commit -q -m "advance main to 0.4.8"
C2="$(git -C "${REPO}" rev-parse HEAD)"

# Trusted origin/main points to C2
git -C "${REPO}" update-ref refs/remotes/origin/main "${C2}"

# Commit D1 -> D2 (diverged side branch from C1, NOT on origin/main)
git -C "${REPO}" checkout -q -b feat/side "${C1}"
cat > "${REPO}/engine-manifest.json" <<'JSON'
{"appVersion":"0.4.7","engineVersion":"159.0.1-side"}
JSON
git -C "${REPO}" add engine-manifest.json
git -C "${REPO}" commit -q -m "diverged branch commit 1"
D1="$(git -C "${REPO}" rev-parse HEAD)"

printf 'side 2\n' > "${REPO}/side.txt"
git -C "${REPO}" add side.txt
git -C "${REPO}" commit -q -m "diverged branch commit 2"
D2="$(git -C "${REPO}" rev-parse HEAD)"

git -C "${REPO}" checkout -q main

PASS_COUNT=0
fail() {
  echo "test-verify-reuse-run-sha: FAIL: $*" >&2
  exit 1
}

run_expect_pass() {
  local name="$1"
  local run_sha="$2"
  local target_sha="$3"
  local tag="$4"
  local wf_ref="$5"
  local want_app="$6"
  local want_eng="$7"
  local out_file="${WORK}/${name}.out"
  local man_file="${WORK}/${name}.manifest.json"
  : > "${out_file}"
  rm -f "${man_file}"
  if ! RUN_SHA="${run_sha}" TARGET_SHA="${target_sha}" TAG="${tag}" \
       WORKFLOW_REF="${wf_ref}" TRUSTED_MAIN_REF="refs/remotes/origin/main" \
       REUSE_RUN_ID="999" REPO_DIR="${REPO}" MANIFEST_OUT="${man_file}" GITHUB_OUTPUT="${out_file}" \
       bash "${SCRIPT}" 2>"${WORK}/${name}.err"; then
    cat "${WORK}/${name}.err" >&2
    fail "${name}: expected PASS, got non-zero exit"
  fi
  local got want
  got="$(cat "${out_file}")"
  want="$(printf 'artifact_sha=%s\napp_version=%s\nengine_version=%s' "${run_sha}" "${want_app}" "${want_eng}")"
  if [[ "${got}" != "${want}" ]]; then
    fail "${name}: outputs mismatch:\ngot:\n${got}\nwant:\n${want}"
  fi
  local file_eng
  file_eng="$(node -e "const fs=require('fs'); console.log(JSON.parse(fs.readFileSync(process.argv[1],'utf8')).engineVersion)" "${man_file}")"
  if [[ "${file_eng}" != "${want_eng}" ]]; then
    fail "${name}: manifest file engineVersion='${file_eng}', want '${want_eng}'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}

run_expect_fail() {
  local name="$1"
  local run_sha="$2"
  local target_sha="$3"
  local tag="$4"
  local wf_ref="$5"
  local want_err="$6"
  local out_file="${WORK}/${name}.out"
  local err_file="${WORK}/${name}.err"
  : > "${out_file}"
  if RUN_SHA="${run_sha}" TARGET_SHA="${target_sha}" TAG="${tag}" \
       WORKFLOW_REF="${wf_ref}" TRUSTED_MAIN_REF="refs/remotes/origin/main" \
       REUSE_RUN_ID="999" REPO_DIR="${REPO}" GITHUB_OUTPUT="${out_file}" \
       bash "${SCRIPT}" 2>"${err_file}"; then
    fail "${name}: expected FAIL, but succeeded"
  fi
  if ! grep -qF "${want_err}" "${err_file}"; then
    cat "${err_file}" >&2
    fail "${name}: stderr missing '${want_err}'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}

# 1. Same SHA on refs/heads/main passes (no tag yet)
run_expect_pass "same-sha-on-main" "${C2}" "${C2}" "v0.4.8" "refs/heads/main" "0.4.8" "159.0.2"

# 2. Ancestor SHA on refs/heads/main passes even though HEAD (C2) changed engine-manifest.json;
#    manifest metadata MUST come from C1 (0.4.7 / 159.0.1), NOT HEAD!
run_expect_pass "ancestor-sha-with-head-manifest-drift" "${C1}" "${C2}" "v0.4.7" "refs/heads/main" "0.4.7" "159.0.1"

# 3. Diverged non-ancestor branch SHA is rejected
run_expect_fail "diverged-non-ancestor" "${D1}" "${C2}" "v0.4.7" "refs/heads/main" "is not an ancestor"

# 4. Non-main workflow_dispatch ref is rejected even when RUN_SHA is an ancestor of TARGET_SHA
run_expect_fail "non-main-dispatch-rejected" "${D1}" "${D2}" "v0.4.7" "refs/heads/feat/side" "non-main ref"

# 5. Side-branch commit that is an ancestor of TARGET_SHA (D2) but NOT an ancestor of trusted origin/main is rejected
run_expect_fail "not-ancestor-of-trusted-main" "${D1}" "${D2}" "v0.4.7" "refs/heads/main" "trusted main"

# 6. Descendant SHA (C2 is child of C1, not ancestor of C1) is rejected
run_expect_fail "descendant-rejected" "${C2}" "${C1}" "v0.4.8" "refs/heads/main" "is not an ancestor"

# 7. Unreachable commit SHA is rejected
run_expect_fail "unreachable-sha" "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef" "${C2}" "v0.4.7" "refs/heads/main" "not a reachable commit"

# 8. Existing tag pointing to matching RUN_SHA passes
git -C "${REPO}" tag v0.4.7 "${C1}"
run_expect_pass "existing-tag-match" "${C1}" "${C2}" "v0.4.7" "refs/heads/main" "0.4.7" "159.0.1"

# 9. Existing tag pointing to a DIFFERENT commit rejects even if RUN_SHA is an ancestor of main
git -C "${REPO}" tag v0.4.8 "${C2}"
run_expect_fail "existing-tag-mismatch" "${C1}" "${C2}" "v0.4.8" "refs/heads/main" "does not match existing tag"

# 10. Fail-closed artifact zip digest verification
ZIP_FIXTURE="${WORK}/artifact.zip"
printf 'fake-zip-bytes-for-digest-check\n' > "${ZIP_FIXTURE}"
if command -v sha256sum >/dev/null 2>&1; then
  GOOD_HEX="$(sha256sum "${ZIP_FIXTURE}" | awk '{print $1}')"
else
  GOOD_HEX="$(shasum -a 256 "${ZIP_FIXTURE}" | awk '{print $1}')"
fi
BAD_HEX="0000000000000000000000000000000000000000000000000000000000000000"

bash "${SCRIPT}" --verify-zip-digest "zan-release-darwin-arm64" "123" "sha256:${GOOD_HEX}" "${ZIP_FIXTURE}"
PASS_COUNT=$((PASS_COUNT + 1))

for bad_case in \
  "missing-digest::missing or unsupported zip digest" \
  "unrecognized-algo:sha512:${GOOD_HEX}${GOOD_HEX}:missing or unsupported zip digest" \
  "malformed-hex:sha256:not-a-valid-hex:missing or unsupported zip digest" \
  "digest-mismatch:sha256:${BAD_HEX}:zip digest mismatch"; do
  cname="${bad_case%%:*}"
  rest="${bad_case#*:}"
  cdigest="${rest%:*}"
  cwant="${bad_case##*:}"
  if bash "${SCRIPT}" --verify-zip-digest "zan-release-darwin-arm64" "123" "${cdigest}" "${ZIP_FIXTURE}" 2>"${WORK}/${cname}.err"; then
    fail "zip-digest (${cname}): expected FAIL, but succeeded"
  fi
  if ! grep -qF "${cwant}" "${WORK}/${cname}.err"; then
    cat "${WORK}/${cname}.err" >&2
    fail "zip-digest (${cname}): stderr missing '${cwant}'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
done

# 11. Verify release.yml retains all security invariants and uses fail-closed helpers
python3 - "${RELEASE_YML}" <<'PY'
import json
import re
import subprocess
import sys
text = open(sys.argv[1], encoding="utf-8").read()
required_snippets = [
    "Import AFK Developer ID signing keychain",
    "Package, sign, and notarize Zan.app & Zan.dmg",
    "Verify packaged browser profile actions",
    "Verify packaged browser layout actions",
    'WORKFLOW_REF="${GITHUB_REF}"',
    'TRUSTED_MAIN_REF="refs/remotes/origin/main"',
    "bash .github/scripts/verify-reuse-run-sha.sh",
    'bash .github/scripts/verify-reuse-run-sha.sh --verify-zip-digest "${art_name}" "${art_id}" "${art_digest}" "${zip_path}"',
    'git show "${ARTIFACT_SHA}:engine-manifest.json"',
    '--engine-manifest "${MANIFEST_PATH}"',
    'ARTIFACT_SHA: ${{ steps.reuse.outputs.artifact_sha || github.sha }}',
]
for snippet in required_snippets:
    if snippet not in text:
        sys.exit(f"release.yml missing required invariant: {snippet!r}")
for package in ("${{ runner.temp }}/Zan.app", "C:/Program Files/Zan/Application/chrome.exe"):
    actions = []
    for suite, minutes in (("profile", 3), ("layout", 2)):
        step = (f"      - name: Verify packaged browser {suite} actions\n"
                f"        timeout-minutes: {minutes}\n"
                "        uses: ./.github/actions/real-browser\n"
                "        with:\n"
                f"          package: {package}\n")
        if suite == "layout":
            step += "          suite: layout\n"
        actions.append(step)
    if text.count("\n".join(actions)) != 1:
        sys.exit(f"Missing ordered profile and layout checks for {package}")
# Exercise the workflow's actual jq predicate for both packages.
query, = [q for q in re.findall(r"jq -e '([^']+)'", text) if "Verify packaged browser profile actions" in q]
jobs = [{"name": name, "steps": [{"name": f"Verify packaged browser {suite} actions", "conclusion": "success"}
                                for suite in ("profile", "layout")]}
        for name in ("macOS arm64 (Native GPU UI + DMG + AFK Signing)",
                     "Windows x64 (Native GPU UI + Installer + Portable Zip)")]
def check(expected):
    result = subprocess.run(["jq", "-e", query], input=json.dumps({"jobs": jobs}), text=True, stdout=subprocess.PIPE)
    if result.returncode != expected:
        sys.exit(f"Unexpected packaged browser reuse decision: {result.returncode} for {jobs}")
check(0)
for job in jobs:
    for step in job["steps"]:
        step["conclusion"] = "skipped"
        check(1)
        step["conclusion"] = "success"
if 'diff -u <(git show "${RUN_SHA}:engine-manifest.json") engine-manifest.json' in text:
    sys.exit("release.yml must not require HEAD engine-manifest.json to equal RUN_SHA")
if 'if [[ "${art_digest}" == sha256:* ]]; then' in text:
    sys.exit("release.yml must not silently skip missing/non-sha256 artifact digests")
PY
PASS_COUNT=$((PASS_COUNT + 1))

echo "test-verify-reuse-run-sha: PASS (${PASS_COUNT} checks)"
