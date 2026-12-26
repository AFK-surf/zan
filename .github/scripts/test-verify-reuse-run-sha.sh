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

# 9b. Release execution surface diff guardrail between RUN_SHA and TARGET_SHA (HEAD)
# Seed baseline files on a clean branch rooted at C2 so each red/green case is tested in isolation.
git -C "${REPO}" checkout -q -b surf-base "${C2}"
mkdir -p "${REPO}/.github/workflows" "${REPO}/.github/scripts" "${REPO}/.github/actions/setup-linux-pion" \
  "${REPO}/scripts/release" "${REPO}/updater/src" "${REPO}/ui" "${REPO}/installer" "${REPO}/docs"
printf 'name: Release Zan\n' > "${REPO}/.github/workflows/release.yml"
printf 'console.log("publish");\n' > "${REPO}/scripts/release/publish-r2-release.mjs"
printf 'console.log("test");\n' > "${REPO}/scripts/release/publish-r2-release.test.mjs"
printf 'export const state = 1;\n' > "${REPO}/scripts/release/r2-state.mjs"
printf 'export const s3 = 1;\n' > "${REPO}/scripts/release/r2-s3.mjs"
printf 'export const winPion = 1;\n' > "${REPO}/scripts/release/win-pion-build.mjs"
printf 'fn main() {}\n' > "${REPO}/updater/src/main.pion"
printf '# Changelog\n' > "${REPO}/CHANGELOG.md"
printf '#!/usr/bin/env bash\n' > "${REPO}/.github/scripts/verify-reuse-run-sha.sh"
printf '#!/usr/bin/env bash\n' > "${REPO}/.github/scripts/fetch-prebuilt-pion.sh"
printf '#!/usr/bin/env bash\n' > "${REPO}/.github/scripts/classify-ci-changes.sh"
printf 'name: setup-linux-pion\n' > "${REPO}/.github/actions/setup-linux-pion/action.yml"
printf 'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\n' > "${REPO}/ui/deps.env"
printf 'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\n' > "${REPO}/installer/deps.env"
git -C "${REPO}" add .
git -C "${REPO}" commit -q -m "seed release execution surfaces"
S0="$(git -C "${REPO}" rev-parse HEAD)"

test_surface_case() {
  local expect="$1"
  local cname="$2"
  local rel_path="$3"
  local new_content="$4"
  git -C "${REPO}" checkout -q -B "surf-${cname}" "${S0}"
  printf '%s' "${new_content}" > "${REPO}/${rel_path}"
  git -C "${REPO}" add "${rel_path}"
  git -C "${REPO}" commit -q -m "mutate ${rel_path}"
  local head_sha
  head_sha="$(git -C "${REPO}" rev-parse HEAD)"
  git -C "${REPO}" update-ref refs/remotes/origin/main "${head_sha}"
  if [[ "${expect}" == "fail" ]]; then
    run_expect_fail "surface-red-${cname}" "${S0}" "${head_sha}" "v0.4.9" "refs/heads/main" "release execution surface changed"
  else
    run_expect_pass "surface-green-${cname}" "${S0}" "${head_sha}" "v0.4.9" "refs/heads/main" "0.4.8" "159.0.2"
  fi
}

# Red cases: critical release execution surfaces MUST fail-closed
test_surface_case fail "release-yml" ".github/workflows/release.yml" $'name: Release Zan\n# changed\n'
test_surface_case fail "publish-r2" "scripts/release/publish-r2-release.mjs" $'console.log("publish2");\n'
test_surface_case fail "r2-state" "scripts/release/r2-state.mjs" $'export const state = 2;\n'
test_surface_case fail "r2-s3" "scripts/release/r2-s3.mjs" $'export const s3 = 2;\n'
test_surface_case fail "win-pion-build" "scripts/release/win-pion-build.mjs" $'export const winPion = 2;\n'
test_surface_case fail "updater" "updater/src/main.pion" $'fn main() { 1 }\n'
test_surface_case fail "changelog" "CHANGELOG.md" $'# Changelog\n- v0.4.9\n'
test_surface_case fail "verify-script" ".github/scripts/verify-reuse-run-sha.sh" $'#!/usr/bin/env bash\n# changed\n'
test_surface_case fail "fetch-prebuilt-pion" ".github/scripts/fetch-prebuilt-pion.sh" $'#!/usr/bin/env bash\n# changed\n'
test_surface_case fail "setup-linux-pion" ".github/actions/setup-linux-pion/action.yml" $'name: setup-linux-pion\n# changed\n'
test_surface_case fail "ui-pion-rev" "ui/deps.env" $'PION_REV=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\nINVAR_REV=2222222222222222222222222222222222222222\n'
test_surface_case fail "ui-pion-rev-override-last-line" "ui/deps.env" $'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\nPION_REV=eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\n'
test_surface_case fail "installer-pion-rev" "installer/deps.env" $'PION_REV=bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\nINVAR_REV=2222222222222222222222222222222222222222\n'

# Red case: pure rename moving a file out of updater/ must be caught (--no-renames)
git -C "${REPO}" checkout -q -B "surf-updater-rename" "${S0}"
git -C "${REPO}" mv "updater/src/main.pion" "docs/moved-main.pion"
git -C "${REPO}" commit -q -m "rename file out of updater/"
RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
git -C "${REPO}" update-ref refs/remotes/origin/main "${RENAME_SHA}"
run_expect_fail "surface-red-updater-rename" "${S0}" "${RENAME_SHA}" "v0.4.9" "refs/heads/main" "release execution surface changed"

# Green cases: non-release-execution changes MUST NOT be falsely blocked
test_surface_case pass "classify-ci" ".github/scripts/classify-ci-changes.sh" $'#!/usr/bin/env bash\n# unrelated ci change\n'
test_surface_case pass "ui-invar-rev" "ui/deps.env" $'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=cccccccccccccccccccccccccccccccccccccccc\n'
test_surface_case pass "installer-invar-rev" "installer/deps.env" $'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=dddddddddddddddddddddddddddddddddddddddd\n'
test_surface_case pass "test-mjs" "scripts/release/publish-r2-release.test.mjs" $'console.log("test2");\n'

git -C "${REPO}" checkout -q main
git -C "${REPO}" update-ref refs/remotes/origin/main "${C2}"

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
import json, os, re, subprocess, sys, tempfile, textwrap
text = open(sys.argv[1], encoding="utf-8").read()
required_snippets = [
    "Import AFK Developer ID signing keychain",
    "Notarize Zan.app",
    "Notarize Zan.dmg",
    "Staple and verify Zan.dmg",
    "needs: [resolve-version, test-updater, native-ui-offline, macos-arm64, windows-x64, browser-mac, browser-win]",
    "needs.test-updater.result == 'success' && needs.native-ui-offline.result == 'success' && needs.macos-arm64.result == 'success' && needs.windows-x64.result == 'success' &&",
    "needs.browser-mac.result == 'success' && needs.browser-win.result == 'success'",
    '"Test Pion Updater & R2 Proxy"',
    '"Native UI Offline Tests (C++20 Sanitizers & Python)"',
    'select(.status == "completed" and .conclusion == "success") | .run_attempt',
    'python3 .github/scripts/browser_desktops.py stage "$SOURCE_RUN" "$SOURCE_ATTEMPT"',
    'WORKFLOW_REF="${GITHUB_REF}"',
    'TRUSTED_MAIN_REF="refs/remotes/origin/main"',
    "bash .github/scripts/verify-reuse-run-sha.sh",
    'git show "${ARTIFACT_SHA}:engine-manifest.json"',
    '--engine-manifest "${MANIFEST_PATH}"',
    'ARTIFACT_SHA: ${{ steps.reuse.outputs.artifact_sha || github.sha }}',
    '      publish_release:\n        description: "Publish release artifacts to R2 & create/verify Git tag v<version>"\n        type: boolean\n        default: false\n',
    'dispatch from --ref main',
    '--summary-file "${RUNNER_TEMP}/r2-publish-summary.json"',
    '- name: Trigger N-1 -> N dual-platform real upgrade drills',
    'mac-real-upgrade-drill.yml',
    'win-adr010-upgrade-drill.yml',
    '-f allow_full_fallback="${MAC_ALLOW_FULL}"',
    '-f allow_full_fallback="${WIN_ALLOW_FULL}"',
]
for snippet in required_snippets:
    if snippet not in text:
        sys.exit(f"release.yml missing required invariant: {snippet!r}")
publish_marker = "\n  publish-release:\n"
if publish_marker not in text:
    sys.exit("release.yml missing job publish-release")
publish_block = text.split(publish_marker, 1)[1]
publish_header = publish_block.split("\n    steps:\n", 1)[0]
if "\n      actions: write\n" not in publish_header:
    sys.exit("release.yml publish-release must grant actions: write for upgrade drill dispatch")
drill_step_marker = "\n      - name: Trigger N-1 -> N dual-platform real upgrade drills\n"
if drill_step_marker not in publish_block:
    sys.exit("release.yml publish-release missing Trigger N-1 -> N dual-platform real upgrade drills step")
drill_step_block = publish_block.split(drill_step_marker, 1)[1].split("\n      - name: ", 1)[0]
for drill_req in (
    "continue-on-error: true",
    "timeout-minutes: 2",
    "timeout 45 gh workflow run mac-real-upgrade-drill.yml",
    "timeout 45 gh workflow run win-adr010-upgrade-drill.yml",
    'MAC_ALLOW_FULL=false',
    'WIN_ALLOW_FULL=false',
):
    if drill_req not in drill_step_block:
        sys.exit(f"release.yml upgrade drill step missing {drill_req!r}")
if "allow_full_fallback=false" in drill_step_block or "allow_full_fallback=true" in drill_step_block:
    sys.exit("release.yml upgrade drill step must derive allow_full_fallback from the publish summary")
# Run the whole step against publish summaries with gh stubbed: what each drill is dispatched with, and the step's exit.
drill_script = textwrap.dedent(drill_step_block.split("        run: |\n", 1)[1])
ok = {"darwin-arm64": {"0.5.23": "published", "0.5.22": "too-large"}, "win32-x64": {"0.5.23": "published"}}
def outcomes(mac="published", win="published"):
    return {"deltaOutcomes": {"darwin-arm64": {**ok["darwin-arm64"], "0.5.23": mac}, "win32-x64": {"0.5.23": win}}}
for summary, want_mac, want_win, want_rc in (
    (outcomes(), "false", "false", 0),
    # Left out on purpose for the install the drill runs: that platform's drill alone accepts the full package.
    (outcomes(win="too-large"), "false", "true", 0),
    (outcomes(win="published-not-for-drill"), "false", "true", 0),
    (outcomes(win="layout-change"), "false", "true", 0),
    (outcomes(mac="too-large"), "true", "false", 0),
    (outcomes(mac="too-large", win="too-large"), "true", "true", 0),
    # Could not be built, or an outcome this step does not know: the delta is still demanded and the step fails.
    (outcomes(win="failed"), "false", "false", 1),
    (outcomes(mac="failed", win="too-large"), "false", "true", 1),
    (outcomes(win="skipped"), "false", "false", 1),
    # A summary that does not say.
    ({"deltaBases": ["0.5.23"]}, "false", "false", 1),
    ({"deltaOutcomes": None}, "false", "false", 1),
    ({"deltaOutcomes": {"darwin-arm64": {"0.5.23": "too-large"}}}, "true", "false", 1),
    ({"deltaOutcomes": {"darwin-arm64": {"0.5.22": "too-large"}, "win32-x64": {"0.5.23": None}}}, "false", "false", 1),
):
    with tempfile.TemporaryDirectory() as stub:
        calls = os.path.join(stub, "calls")
        for name, body in (("gh", f'printf \'%s\\n\' "$*" >> "{calls}"'), ("timeout", 'shift; exec "$@"')):
            with open(os.path.join(stub, name), "w") as f:
                f.write(f"#!/bin/sh\n{body}\n")
            os.chmod(os.path.join(stub, name), 0o755)
        summary_path = os.path.join(stub, "summary.json")
        with open(summary_path, "w") as f:
            json.dump({"previousVersion": "0.5.23", **summary}, f)
        chk = subprocess.run(
            ["bash", "-c", drill_script],
            capture_output=True,
            text=True,
            env={**os.environ, "PATH": stub + os.pathsep + os.environ["PATH"], "VER": "0.5.24", "SUMMARY_FILE": summary_path},
        )
        got = open(calls).read().splitlines() if os.path.exists(calls) else []
    common = "--ref main -f base_version=0.5.23 -f target_version=0.5.24 -f feed_base_url=https://zan.bz/r -f allow_full_fallback="
    want = [
        f"workflow run mac-real-upgrade-drill.yml {common}{want_mac}",
        f"workflow run win-adr010-upgrade-drill.yml {common}{want_win}",
    ]
    if got != want or chk.returncode != want_rc:
        sys.exit(f"release.yml drill dispatch for {summary!r}: got {got!r} rc={chk.returncode} {chk.stderr.strip()}, want {want!r} rc={want_rc}")
semver_m = re.search(r"(?m)^\s*SEMVER_RE='([^']+)'$", drill_step_block)
if not semver_m:
    sys.exit("release.yml upgrade drill step missing SEMVER_RE")
semver_re = semver_m.group(1)
for ver, want_ok in (
    ("0.5.17", True),
    ("0.5.18-rc.1", True),
    ("0.5.18-0a", True),
    ("01.2.3", False),
    ("0.5.17-rc..1", False),
    ("0.5.17-01", False),
):
    chk = subprocess.run(
        ["bash", "-c", '[[ "$1" =~ $2 ]]', "_", ver, semver_re],
        capture_output=True,
        text=True,
    )
    got_ok = chk.returncode == 0
    if got_ok != want_ok:
        sys.exit(f"release.yml SEMVER_RE mismatch for {ver!r}: got {got_ok}, want {want_ok}")
if 'diff -u <(git show "${RUN_SHA}:engine-manifest.json") engine-manifest.json' in text:
    sys.exit("release.yml must not require HEAD engine-manifest.json to equal RUN_SHA")
if 'if [[ "${art_digest}" == sha256:* ]]; then' in text:
    sys.exit("release.yml must not silently skip missing/non-sha256 artifact digests")
for job in ("macos-arm64", "windows-x64"):
    marker = f"\n  {job}:\n"
    if marker not in text:
        sys.exit(f"release.yml missing job {job}")
    block = text.split(marker, 1)[1].split("\n    steps:\n", 1)[0]
    if "\n    needs: [resolve-version]\n" not in block:
        sys.exit(f"release.yml {job} must start directly after resolve-version (4-way parallel dry-run)")

# Verify reuse_run_id REQ_JOB loop matches actual job names in release.yml verbatim and rejects bad conclusions.

def extract_job_name(job_id):
    marker = f"\n  {job_id}:\n"
    if marker not in text:
        sys.exit(f"release.yml missing job {job_id}")
    block = text.split(marker, 1)[1].split("\n    steps:\n", 1)[0]
    m = re.search(r"(?m)^    name: (.+)$", block)
    if not m:
        sys.exit(f"release.yml job {job_id} missing name")
    return m.group(1).strip()

expected_req_jobs = [
    extract_job_name("test-updater"),
    extract_job_name("native-ui-offline"),
    extract_job_name("macos-arm64"),
    extract_job_name("windows-x64"),
]
loop_m = re.search(r"(?ms)(          for REQ_JOB in \\\n.*?          done\n)", text)
if not loop_m:
    sys.exit("release.yml missing REQ_JOB loop in Verify prior release run")
loop_block = textwrap.dedent(loop_m.group(1))
header = loop_block.split("; do", 1)[0]
listed_req_jobs = re.findall(r'"([^"]+)"', header)
if listed_req_jobs != expected_req_jobs:
    sys.exit(f"release.yml REQ_JOB list mismatch: {listed_req_jobs!r} != {expected_req_jobs!r}")

def run_req_job_loop(jobs_payload):
    script = "set -euo pipefail\n" + loop_block
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "JOBS_JSON": json.dumps({"jobs": jobs_payload}), "REUSE_RUN_ID": "999", "RUN_ATTEMPT": "1"}
    return subprocess.run(["bash", "-c", script], env=env, capture_output=True, text=True)

base_jobs = [{"name": n, "conclusion": "success"} for n in expected_req_jobs]
ok_res = run_req_job_loop(base_jobs)
if ok_res.returncode != 0:
    sys.exit(f"REQ_JOB loop rejected all-success jobs: {ok_res.stderr}")

offline_name = expected_req_jobs[1]
negative_cases = [
    ("failure", [({**j, "conclusion": "failure"} if j["name"] == offline_name else j) for j in base_jobs]),
    ("cancelled", [({**j, "conclusion": "cancelled"} if j["name"] == offline_name else j) for j in base_jobs]),
    ("skipped", [({**j, "conclusion": "skipped"} if j["name"] == offline_name else j) for j in base_jobs]),
    ("missing", [j for j in base_jobs if j["name"] != offline_name]),
    ("duplicate", base_jobs + [{"name": offline_name, "conclusion": "success"}]),
]
for label, payload in negative_cases:
    res = run_req_job_loop(payload)
    if res.returncode == 0:
        sys.exit(f"REQ_JOB loop unexpectedly accepted negative case '{label}'")
    if offline_name not in res.stderr:
        sys.exit(f"REQ_JOB loop negative case '{label}' missing job name in stderr: {res.stderr!r}")
PY
PASS_COUNT=$((PASS_COUNT + 1))

python3 -B "${HERE}/test_browser_desktops.py"
python3 -B "${HERE}/test_mq_reach_snapshots.py"
python3 -B "${HERE}/test_updater_win_schedule.py"

echo "test-verify-reuse-run-sha: PASS (${PASS_COUNT} checks)"
