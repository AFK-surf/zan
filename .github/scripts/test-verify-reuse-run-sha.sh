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
mkdir -p "${REPO}/.github/workflows" "${REPO}/.github/scripts" \
  "${REPO}/.github/actions/setup-linux-pion" "${REPO}/.github/actions/setup-macos-pion" \
  "${REPO}/.github/actions/setup-win-pion" "${REPO}/.github/actions/setup-invar-deps" \
  "${REPO}/scripts/release" "${REPO}/updater/src" "${REPO}/ui/packages/zan_shell/src" \
  "${REPO}/installer/ui/src" "${REPO}/site/public/changelog" "${REPO}/docs"
printf 'name: Release Zan\n' > "${REPO}/.github/workflows/release.yml"
printf 'console.log("publish");\n' > "${REPO}/scripts/release/publish-r2-release.mjs"
printf 'console.log("test");\n' > "${REPO}/scripts/release/publish-r2-release.test.mjs"
printf 'export const state = 1;\n' > "${REPO}/scripts/release/r2-state.mjs"
printf 'export const s3 = 1;\n' > "${REPO}/scripts/release/r2-s3.mjs"
printf 'export const winPion = 1;\n' > "${REPO}/scripts/release/win-pion-build.mjs"
printf 'fn main() {}\n' > "${REPO}/updater/src/main.pion"
printf 'fn main() {}\n' > "${REPO}/ui/packages/zan_shell/src/main.pion"
printf 'fn main() {}\n' > "${REPO}/installer/ui/src/main.pion"
printf '# Changelog\n' > "${REPO}/CHANGELOG.md"
printf '<html></html>\n' > "${REPO}/site/public/changelog/index.html"
printf '#!/usr/bin/env bash\n' > "${REPO}/.github/scripts/verify-reuse-run-sha.sh"
printf '#!/usr/bin/env bash\n' > "${REPO}/.github/scripts/fetch-prebuilt-pion.sh"
printf '#!/usr/bin/env bash\n' > "${REPO}/.github/scripts/classify-ci-changes.sh"
printf 'name: setup-linux-pion\n' > "${REPO}/.github/actions/setup-linux-pion/action.yml"
printf 'name: setup-macos-pion\n' > "${REPO}/.github/actions/setup-macos-pion/action.yml"
printf 'name: setup-win-pion\n' > "${REPO}/.github/actions/setup-win-pion/action.yml"
printf 'name: setup-invar-deps\n' > "${REPO}/.github/actions/setup-invar-deps/action.yml"
printf 'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\n' > "${REPO}/ui/deps.env"
git -C "${REPO}" add .
git -C "${REPO}" commit -q -m "seed release execution surfaces"
S0="$(git -C "${REPO}" rev-parse HEAD)"

test_surface_case() {
  local expect="$1"
  local cname="$2"
  local rel_path="$3"
  local new_content="$4"
  git -C "${REPO}" checkout -q -B "surf-${cname}" "${S0}"
  mkdir -p "$(dirname "${REPO}/${rel_path}")"
  printf '%s' "${new_content}" > "${REPO}/${rel_path}"
  git -C "${REPO}" add "${rel_path}"
  git -C "${REPO}" commit -q -m "mutate ${rel_path}"
  local head_sha
  head_sha="$(git -C "${REPO}" rev-parse HEAD)"
  git -C "${REPO}" update-ref refs/remotes/origin/main "${head_sha}"
  if [[ "${expect}" == "fail" ]]; then
    run_expect_fail "surface-red-${cname}" "${S0}" "${head_sha}" "v0.4.9" "refs/heads/main" "release execution surface changed"
    if ! grep -qF "${rel_path}" "${WORK}/surface-red-${cname}.err"; then
      cat "${WORK}/surface-red-${cname}.err" >&2
      fail "surface-red-${cname}: stderr missing changed path '${rel_path}'"
    fi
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
test_surface_case fail "package-mac" "scripts/release/package-mac.mjs" $'export const pkgMac = 1;\n'
test_surface_case fail "package-win" "scripts/release/package-win.mjs" $'export const pkgWin = 1;\n'
test_surface_case fail "package-win-sfx" "scripts/release/package-win-sfx.mjs" $'export const pkgSfx = 1;\n'
test_surface_case fail "sign-win" "scripts/release/sign-win.mjs" $'export const signWin = 1;\n'
test_surface_case fail "win-signing-gate" "scripts/release/win-signing-gate.mjs" $'export const gate = 1;\n'
test_surface_case fail "notary-mac" "scripts/release/notary-mac.mjs" $'export const notary = 1;\n'
test_surface_case fail "provision-profile-mac" "scripts/release/provision-profile-mac.mjs" $'export const prof = 1;\n'
test_surface_case fail "configure-afk-signing" "scripts/release/configure-afk-signing.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "native-host-check" "scripts/release/native-host-check.mjs" $'export const host = 1;\n'
test_surface_case fail "version-metadata" "scripts/release/version-metadata.mjs" $'export const meta = 1;\n'
test_surface_case fail "mac-symbols" "scripts/release/mac-symbols.mjs" $'export const sym = 1;\n'
test_surface_case fail "upload-symbols" "scripts/release/upload-symbols.mjs" $'export const up = 1;\n'
test_surface_case fail "size-gate" "scripts/release/size-gate.mjs" $'export const size = 1;\n'
test_surface_case fail "win-pion-env" "scripts/release/win-pion-env.ps1" $'# env\n'
test_surface_case fail "pionc-resolve" "scripts/release/pionc-resolve.mjs" $'export const p = 1;\n'
test_surface_case fail "zan-launcher-mac" "scripts/release/zan-launcher-mac.c" $'int main(void) { return 0; }\n'
test_surface_case fail "entitlements-mac" "scripts/release/entitlements-mac.plist" $'<plist></plist>\n'
test_surface_case fail "entitlements-mac-browser" "scripts/release/entitlements-mac-browser.plist" $'<plist></plist>\n'
test_surface_case fail "entitlements-mac-test-plist" "scripts/release/entitlements-mac_test.plist" $'<plist></plist>\n'
test_surface_case fail "assets-car" "scripts/release/Assets.car" $'BOMStore\n'
test_surface_case fail "zan-icns" "scripts/release/zan.icns" $'icns\n'
test_surface_case fail "zan-ico" "scripts/release/zan.ico" $'ico\n'
test_surface_case fail "zan-icon-bundle" "scripts/release/Zan.icon/Assets/Cat.png" $'png\n'
test_surface_case fail "zan-icon-test-png" "scripts/release/Zan.icon/foo_test.png" $'png\n'
test_surface_case fail "win-icon-asset" "scripts/release/win-icon/CatHead.png" $'png\n'
test_surface_case fail "generate-mac-icon" "scripts/release/generate-mac-icon.swift" $'// swift\n'
test_surface_case fail "generate-win-icon" "scripts/release/generate-win-icon.py" $'# py\n'
test_surface_case fail "engine-zan-gpu-api-h" "engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h" $'#pragma once\n'
test_surface_case fail "engine-zan-remote-api-h" "engine/overlay/chrome/browser/ui/zan/zan_remote_api.h" $'#pragma once\n'
test_surface_case fail "engine-zan-remote-win-api-h" "engine/overlay/chrome/browser/ui/zan/zan_remote_win_api.h" $'#pragma once\n'
test_surface_case fail "engine-zan-diag-abi-h" "engine/overlay/chrome/browser/ui/zan/zan_diag_abi.h" $'#pragma once\n'
test_surface_case fail "engine-zan-invar-abi-h" "engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h" $'#pragma once\n'
test_surface_case fail "engine-zan-drm-webview-api-h" "engine/overlay/chrome/browser/ui/zan/zan_drm_webview_api.h" $'#pragma once\n'
test_surface_case fail "engine-sync-engine-mjs" "engine/scripts/sync-engine.mjs" $'export const sync = 1;\n'
test_surface_case fail "engine-build-id-mjs" "engine/scripts/engine-build-id.mjs" $'export const id = 1;\n'
test_surface_case fail "engine-gen-args-mjs" "engine/scripts/gen-args.mjs" $'export const args = 1;\n'
test_surface_case fail "updater" "updater/src/main.pion" $'fn main() { 1 }\n'
test_surface_case fail "ui-packages" "ui/packages/zan_shell/src/main.pion" $'fn main() { 1 }\n'
test_surface_case fail "ui-native-c" "ui/native/foo.c" $'int foo(void) { return 1; }\n'
test_surface_case fail "ui-native-nested" "ui/native/nested/bar.h" $'#pragma once\n'
test_surface_case fail "ui-native-test-dir-prod" "ui/native/foo_test.d/prod.c" $'int prod(void) { return 1; }\n'
test_surface_case fail "build-mac-gpu" "ui/scripts/build-mac-gpu.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "build-mac-remote" "ui/scripts/build-mac-remote.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "build-win-gpu" "ui/scripts/build-win-gpu.py" $'# py\n'
test_surface_case fail "build-win-remote" "ui/scripts/build-win-remote.py" $'# py\n'
test_surface_case fail "remote-cc" "ui/scripts/remote-cc" $'#!/usr/bin/env sh\n'
test_surface_case fail "cpp-host-harness" "ui/scripts/cpp_host_harness.py" $'# py\n'
test_surface_case fail "win-subprocess" "ui/scripts/win_subprocess.py" $'# py\n'
test_surface_case fail "fetch-deps" "ui/scripts/fetch-deps.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "deps-icons" "ui/scripts/deps-icons.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "gen-icon-pack" "ui/scripts/gen_icon_pack.py" $'# py\n'
test_surface_case fail "icon-map" "ui/scripts/icon_map.txt" $'home\n'
test_surface_case fail "icon-pack-invar-icons" "ui/scripts/icon_pack_invar_icons/pack.pion.in" $'// pack\n'
test_surface_case fail "icon-pack-invar-icons-test-svg" "ui/scripts/icon_pack_invar_icons/foo_test.svg" $'<svg></svg>\n'
test_surface_case fail "icon-pack-empty" "ui/scripts/icon_pack_empty/pack.pion.in" $'// pack\n'
test_surface_case fail "verify-native-ui" "ui/scripts/verify-native-ui.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "installer" "installer/ui/src/main.pion" $'fn main() { 1 }\n'
test_surface_case fail "changelog" "CHANGELOG.md" $'# Changelog\n- v0.4.9\n'
test_surface_case fail "site-changelog" "site/public/changelog/index.html" $'<html>v0.4.9</html>\n'
test_surface_case fail "verify-script" ".github/scripts/verify-reuse-run-sha.sh" $'#!/usr/bin/env bash\n# changed\n'
test_surface_case fail "fetch-prebuilt-pion" ".github/scripts/fetch-prebuilt-pion.sh" $'#!/usr/bin/env bash\n# changed\n'
test_surface_case fail "browser-desktops" ".github/scripts/browser_desktops.py" $'# py\n'
test_surface_case fail "ensure-win-unzip" ".github/scripts/ensure-win-unzip.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "setup-linux-pion" ".github/actions/setup-linux-pion/action.yml" $'name: setup-linux-pion\n# changed\n'
test_surface_case fail "setup-macos-pion" ".github/actions/setup-macos-pion/action.yml" $'name: setup-macos-pion\n# changed\n'
test_surface_case fail "setup-win-pion" ".github/actions/setup-win-pion/action.yml" $'name: setup-win-pion\n# changed\n'
test_surface_case fail "setup-invar-deps" ".github/actions/setup-invar-deps/action.yml" $'name: setup-invar-deps\n# changed\n'
test_surface_case fail "ui-pion-rev" "ui/deps.env" $'PION_REV=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\nINVAR_REV=2222222222222222222222222222222222222222\n'
test_surface_case fail "ui-pion-rev-override-last-line" "ui/deps.env" $'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\nPION_REV=eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\n'
test_surface_case fail "ui-invar-rev" "ui/deps.env" $'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=cccccccccccccccccccccccccccccccccccccccc\n'
test_surface_case fail "ui-invar-rev-override-last-line" "ui/deps.env" $'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\nINVAR_REV=dddddddddddddddddddddddddddddddddddddddd\n'

# Red case: pure rename moving a file out of updater/ must be caught (--no-renames)
git -C "${REPO}" checkout -q -B "surf-updater-rename" "${S0}"
git -C "${REPO}" mv "updater/src/main.pion" "docs/moved-main.pion"
git -C "${REPO}" commit -q -m "rename file out of updater/"
RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
git -C "${REPO}" update-ref refs/remotes/origin/main "${RENAME_SHA}"
run_expect_fail "surface-red-updater-rename" "${S0}" "${RENAME_SHA}" "v0.4.9" "refs/heads/main" "release execution surface changed"

# Green cases: non-release-execution changes MUST NOT be falsely blocked
test_surface_case pass "classify-ci" ".github/scripts/classify-ci-changes.sh" $'#!/usr/bin/env bash\n# unrelated ci change\n'
test_surface_case pass "ui-deps-comment-only" "ui/deps.env" $'# comment only\nPION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\n'
test_surface_case pass "test-mjs" "scripts/release/publish-r2-release.test.mjs" $'console.log("test2");\n'
test_surface_case pass "docs-policy" "docs/release-policy.md" $'# Release Policy\n'
test_surface_case pass "release-cut" "scripts/release/release-cut.mjs" $'export const cut = 1;\n'
test_surface_case pass "release-cut-test" "scripts/release/release-cut.test.mjs" $'export const t = 1;\n'
test_surface_case pass "package-win-sfx-test" "scripts/release/package-win-sfx.test.mjs" $'export const t = 1;\n'
test_surface_case pass "mac-upgrade-drill" "scripts/release/mac_real_upgrade_drill.py" $'# drill\n'
test_surface_case pass "test-mac-upgrade-drill" "scripts/release/test_mac_real_upgrade_drill.py" $'# test\n'
test_surface_case pass "check-changelog-drift" "scripts/release/check-changelog-drift.mjs" $'export const d = 1;\n'
test_surface_case pass "check-chromium-channel" "scripts/release/check-chromium-channel.mjs" $'export const c = 1;\n'
test_surface_case pass "engine-freeze" "scripts/release/engine-freeze.mjs" $'export const f = 1;\n'
test_surface_case pass "ui-policy-test-cc" "ui/scripts/foo_policy_test.cc" $'int main() { return 0; }\n'
test_surface_case pass "ui-real-browser-profiles" "ui/scripts/real_browser/profiles.py" $'# profiles\n'
test_surface_case pass "ui-pkg-unit-test" "ui/packages/zan_shell/src/foo_test.pion" $'fn test_foo() {}\n'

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
publish_block = text.split("\n  publish-release:\n", 1)[1]
for required in ("Notarize Zan.app", "Notarize Zan.dmg", "Staple and verify Zan.dmg",
                 "Import AFK Developer ID signing keychain", "verify-reuse-run-sha.sh",
                 'git show "${ARTIFACT_SHA}:engine-manifest.json"', '--engine-manifest "${MANIFEST_PATH}"',
                 'browser_desktops.py stage "$SOURCE_RUN" "$SOURCE_ATTEMPT"', 'TRUSTED_MAIN_REF="refs/remotes/origin/main"',
                 'select(.status == "completed" and .conclusion == "success") | .run_attempt'):
    if required not in text:
        sys.exit(f"release.yml missing {required}")
publish_header, steps = publish_block.split("\n    steps:\n", 1)
required_jobs = ("test-updater", "native-ui-offline", "macos-arm64", "windows-x64", "browser-mac", "browser-win")
dependencies = re.search(r"(?m)^    needs: \[(.*)\]$", publish_header).group(1).split(", ")
condition = " ".join(publish_header.split("\n    if:", 1)[1].split("\n    concurrency:", 1)[0].split())
success = " && ".join(f"needs.{job}.result == 'success'" for job in required_jobs)
publish_input = re.split(r"\n      \w+:", text.split("\n      publish_release:", 1)[1], 1)[0]
for gate, actual, expected in (
    ("publish dependencies", set(dependencies), {"resolve-version", *required_jobs}),
    ("fresh build", condition.endswith(f"({success})) " + "}}"), True),
    ("publish opt-in", re.findall(r"(?m)^        default: (.+)$", publish_input), ["false"]),
    ("dispatch ref", re.findall(r'(?m)^ +WORKFLOW_REF="([^"]+)"', steps), ["${GITHUB_REF}"]),
    ("release provenance", re.findall(r"(?m)^ +ARTIFACT_SHA: (.+)$", steps), ["${{ steps.reuse.outputs.artifact_sha || github.sha }}"] * 2),
):
    if actual != expected:
        sys.exit(f"release.yml {gate}: expected {expected}, got {actual}")
if "actions: write" not in publish_header:
    sys.exit("upgrade drill dispatch needs actions: write")
drill_step_block = steps.split("Trigger N-1 -> N dual-platform real upgrade drills\n", 1)[1].split("\n      - name: ", 1)[0]
if "continue-on-error: true" not in drill_step_block or "timeout-minutes: 2" not in drill_step_block:
    sys.exit("upgrade drills must be bounded and non-blocking")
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
for ver, want_ok in (("0.5.17", True), ("0.5.18-rc.1", True), ("0.5.18-0a", True),
                     ("01.2.3", False), ("0.5.17-rc..1", False), ("0.5.17-01", False)):
    got_ok = subprocess.run(["bash", "-c", '[[ "$1" =~ $2 ]]', "_", ver, semver_re]).returncode == 0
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

expected_req_jobs = [extract_job_name(job) for job in ("test-updater", "native-ui-offline", "macos-arm64", "windows-x64")]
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
negative_cases = [("missing", base_jobs[:1] + base_jobs[2:]), ("duplicate", base_jobs + [base_jobs[1]])]
for status in ("failure", "cancelled", "skipped"):
    negative_cases.append((status, [base_jobs[0], {**base_jobs[1], "conclusion": status}, *base_jobs[2:]]))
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
