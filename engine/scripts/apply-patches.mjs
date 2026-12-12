#!/usr/bin/env node
import { verifyChildProbeBinding } from "./verify-child-probe-binding.mjs";
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const chromiumSrc = process.argv[2];
if (!chromiumSrc || !fs.existsSync(path.join(chromiumSrc, "chrome", "VERSION"))) {
  console.error("Usage: node engine/scripts/apply-patches.mjs <path/to/chromium/src>");
  process.exit(1);
}

const engineDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const overlayDir = path.join(engineDir, "overlay");

// Host and UI ship separately. Bake the shell's declared spacing into this
// host when applying its patches; this adds no per-window state or ABI field.
const shellUiDir = path.join(engineDir, "../ui/packages/shell_ui");
const frameSource = fs.readFileSync(path.join(shellUiDir, "shell_frame.pion"), "utf8");
const spacingSource = fs.readFileSync(path.join(shellUiDir, "shell_style.pion"), "utf8");
function sidebarInset(kind) {
  const token = frameSource.match(new RegExp(`^pub let SHELL_${kind}_TRAILING_INSET : Double = (SP_\\d+)$`, "m"))?.[1];
  const value = token && spacingSource.match(new RegExp(`^pub let ${token} : Double = (\\d+)\\.0$`, "m"))?.[1];
  if (!value) throw new Error(`Missing integral ${kind} sidebar spacing token`);
  return Number(value);
}
const flyoutExtraPadding = sidebarInset("FLYOUT") - sidebarInset("DOCKED");

// Explicit allowlist of the 14 retired Stage 3C-2 legacy WebUI overlay files.
// Never recursively delete unknown files/dirs inside chrome/browser/ui/zan so
// maintainers' local WIP files are never lost on incremental patch runs.
const RETIRED_ZAN_OVERLAY_FILES = [
  "zan_data_bridge.cc",
  "zan_data_bridge.h",
  "zan_extensions_bridge.cc",
  "zan_extensions_bridge.h",
  "zan_host_handler.cc",
  "zan_host_handler.h",
  "zan_page_bridge.cc",
  "zan_page_bridge.h",
  "zan_shell_data_source.cc",
  "zan_shell_data_source.h",
  "zan_shell_tag.cc",
  "zan_shell_tag.h",
  "zan_shell_ui.cc",
  "zan_shell_ui.h",
];

function copyTree(srcDir, dstDir) {
  fs.mkdirSync(dstDir, { recursive: true });
  for (const entry of fs.readdirSync(srcDir, { withFileTypes: true })) {
    const srcPath = path.join(srcDir, entry.name);
    const dstPath = path.join(dstDir, entry.name);
    if (entry.isDirectory()) {
      copyTree(srcPath, dstPath);
    } else {
      const next = fs.readFileSync(srcPath);
      if (fs.existsSync(dstPath) && fs.readFileSync(dstPath).equals(next)) {
        continue;
      }
      fs.writeFileSync(dstPath, next);
      console.log(`overlay: ${path.relative(chromiumSrc, dstPath)}`);
    }
  }
}

/**
 * Cleanly removes ONLY the 14 explicitly retired legacy WebUI overlay files and
 * reverts the 2 retired pre-3C-2 WebUI upstream hooks on warm Chromium trees
 * (no-op on cold upstream M159 trees; preserves unknown local WIP files).
 */
function unpatchLegacyWebUi(srcRoot) {
  const zanOverlayDir = path.join(srcRoot, "chrome", "browser", "ui", "zan");
  for (const name of RETIRED_ZAN_OVERLAY_FILES) {
    const stalePath = path.join(zanOverlayDir, name);
    try {
      if (fs.lstatSync(stalePath).isFile()) {
        fs.unlinkSync(stalePath);
        const rel = path.relative(srcRoot, stalePath).split(path.sep).join("/");
        console.log(`pruned retired overlay: ${rel}`);
      }
    } catch (err) {
      if (err?.code !== "ENOENT") {
        throw err;
      }
    }
  }
  const configsPath = path.join(srcRoot, "chrome/browser/ui/webui/chrome_web_ui_configs.cc");
  if (fs.existsSync(configsPath)) {
    const orig = fs.readFileSync(configsPath, "utf8");
    const next = orig
      .replace(/\n#include "chrome\/browser\/ui\/zan\/zan_shell_ui\.h"/g, "")
      .replace(/\n  map\.AddWebUIConfig\(std::make_unique<zan::ZanShellUIConfig>\(\)\);/g, "");
    if (next !== orig) {
      fs.writeFileSync(configsPath, next);
      console.log("unpatched legacy WebUI: chrome/browser/ui/webui/chrome_web_ui_configs.cc");
    }
  }
  const webuiGnPath = path.join(srcRoot, "chrome/browser/ui/webui/BUILD.gn");
  if (fs.existsSync(webuiGnPath)) {
    const orig = fs.readFileSync(webuiGnPath, "utf8");
    const next = orig.replace(/\n    "\/\/chrome\/browser\/ui\/zan",/g, "");
    if (next !== orig) {
      fs.writeFileSync(webuiGnPath, next);
      console.log("unpatched legacy WebUI: chrome/browser/ui/webui/BUILD.gn");
    }
  }
}

function replaceOnce(src, from, to, label) {
  const first = src.indexOf(from);
  if (first === -1) {
    throw new Error(`Anchor not found (${label})`);
  }
  const second = src.indexOf(from, first + from.length);
  if (second !== -1) {
    throw new Error(`Anchor matched multiple times (${label})`);
  }
  return src.slice(0, first) + to + src.slice(first + from.length);
}

const selfScriptPath = fileURLToPath(import.meta.url);
const selfScriptHash = crypto
  .createHash("sha256")
  .update(fs.readFileSync(selfScriptPath, "utf8"), "utf8")
  .update(String(flyoutExtraPadding))
  .digest("hex");

const patchStatePath = path.join(chromiumSrc, ".zan-patch-state.json");
let patchState = {};
if (fs.existsSync(patchStatePath)) {
  let parsed;
  try {
    parsed = JSON.parse(fs.readFileSync(patchStatePath, "utf8"));
  } catch (err) {
    throw new Error(
      `Corrupt warm-tree patch state ${patchStatePath}: ${err.message} (revert patched files with git checkout and remove .zan-patch-state.json)`
    );
  }
  if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) {
    throw new Error(
      `Corrupt warm-tree patch state ${patchStatePath}: expected JSON object`
    );
  }
  patchState = parsed;
}

function sha256Text(text) {
  return crypto.createHash("sha256").update(text, "utf8").digest("hex");
}

const pendingPatches = [];

function patchFile(relPath, marker, transform) {
  pendingPatches.push({ relPath, marker, transform });
}

function runRegisteredPatches() {
  verifyChildProbeBinding(chromiumSrc);
  // Phase 1 (Preflight): verify ALL already-marked files BEFORE mutating any
  // file on disk so a stale/legacy warm tree surfaces every file to revert in
  // one deterministic error (1-shot recovery instead of N iterative failures).
  const stale = [];
  for (const { relPath, marker } of pendingPatches) {
    const fullPath = path.join(chromiumSrc, relPath);
    const original = fs.readFileSync(fullPath, "utf8");
    const prev = patchState[relPath];
    const hasNewMarker = original.includes(marker);
    const hasOldRecordedMarker =
      Boolean(prev && typeof prev.marker === "string" && prev.marker !== marker && original.includes(prev.marker));
    if (!hasNewMarker && !hasOldRecordedMarker) {
      continue;
    }
    const fileHash = sha256Text(original);
    if (!prev || prev.marker !== marker) {
      stale.push({
        relPath,
        reason: hasOldRecordedMarker
          ? `Warm-tree patch marker changed ("${prev.marker}" -> "${marker}")`
          : `Unverified warm-tree patch state (marker "${marker}" present without trusted .zan-patch-state.json digest)`,
      });
    } else if (prev.scriptHash !== selfScriptHash) {
      stale.push({ relPath, reason: `Warm-tree patch script drift (marker "${marker}" reused after apply-patches.mjs changed)` });
    } else if (prev.fileHash !== fileHash) {
      stale.push({ relPath, reason: `Warm-tree patch content drift (marker "${marker}" present, but file contents drifted)` });
    }
  }
  if (stale.length > 0) {
    const details = stale.map((s) => `  - ${s.relPath}: ${s.reason}`).join("\n");
    const checkoutCmd = `git checkout -- ${stale.map((s) => s.relPath).join(" ")}`;
    throw new Error(
      `Warm-tree patch preflight failed for ${stale.length} file(s) (no files modified):\n${details}\nRevert all listed files together and re-run:\n  ${checkoutCmd}`
    );
  }

  // Phase 2 (Apply): preflight passed with 0 stale files; now sync overlay,
  // clean retired legacy WebUI files, and apply remaining patches.
  copyTree(overlayDir, chromiumSrc);
  unpatchLegacyWebUi(chromiumSrc);
  for (const { relPath, marker, transform } of pendingPatches) {
    const fullPath = path.join(chromiumSrc, relPath);
    const original = fs.readFileSync(fullPath, "utf8");
    if (original.includes(marker)) {
      console.log(`already patched: ${relPath}`);
      continue;
    }
    const updated = transform(original);
    if (updated === original || !updated.includes(marker)) {
      throw new Error(`Failed to apply Zan hook to ${relPath}`);
    }
    fs.writeFileSync(fullPath, updated, "utf8");
    patchState[relPath] = { marker, scriptHash: selfScriptHash, fileHash: sha256Text(updated) };
    console.log(`patched: ${relPath}`);
  }
}

patchFile("base/check.cc", "// ZAN_RELEASE_DUMP_SEVERITY", (src) => {
  const severityReturn = "  return DCHECK_IS_ON() ? LOGGING_DCHECK : LOGGING_ERROR;\n";
  return replaceOnce(
    src,
    "LogSeverity GetDumpSeverity() {\n#if defined(OFFICIAL_BUILD)\n" + severityReturn,
    "LogSeverity GetDumpSeverity() {\n// ZAN_RELEASE_DUMP_SEVERITY\n" +
      "#if defined(OFFICIAL_BUILD) || (!DCHECK_IS_ON() && defined(NDEBUG))\n" + severityReturn,
    "base_check:release_dump_severity"
  );
});

patchFile("chrome/browser/ui/tabs/tab_strip_prefs.cc", "// ZAN_DEFAULT_VERTICAL_TABS", (src) =>
  replaceOnce(
    src,
    "registry->RegisterBooleanPref(prefs::kVerticalTabsEnabled, false);",
    'registry->RegisterBooleanPref(prefs::kVerticalTabsEnabled, true);  // ZAN_DEFAULT_VERTICAL_TABS\n  registry->RegisterBooleanPref("zan.top_toolbar_visible", false);',
    "tab_strip_prefs:default_vertical_tabs"
  )
);

// Continue where you left off is the shell's default; `--disable-zan-shell`,
// an explicit user choice and enterprise policy keep Chromium's semantics.
patchFile("chrome/browser/prefs/session_startup_pref.cc", "ZAN_DEFAULT_CONTINUE_SESSION", (src) => {
  const out = replaceOnce(
    src,
    '#include "chrome/common/pref_names.h"\n',
    '#include "chrome/common/pref_names.h"\n#include "chrome/browser/ui/zan/zan_switches.h"\n',
    "session_startup_pref:zan_switches_include"
  );
  return replaceOnce(
    out,
    "SessionStartupPref::Type SessionStartupPref::GetDefaultStartupType() {\n",
    "SessionStartupPref::Type SessionStartupPref::GetDefaultStartupType() {\n" +
      "  // ZAN_DEFAULT_CONTINUE_SESSION\n" +
      "  if (zan::IsShellEnabled()) {\n    return SessionStartupPref::LAST;\n  }\n",
    "session_startup_pref:default_continue_session"
  );
});

// One window hosts every profile (Route D members are real browsers that
// Chromium lists as last opened), so startup opens only the last used profile.
// Every other last-opened profile, standalone windows included, stays unloaded
// until the user switches to it. Its member window then restores its last
// session if it is set to continue where it left off; configured startup pages
// are not opened there.
patchFile("chrome/browser/ui/startup/startup_browser_creator.cc", "ZAN_SINGLE_WINDOW_PROFILE_STARTUP", (src) => {
  const out = replaceOnce(
    src,
    '#include "chrome/browser/ui/startup/startup_browser_creator.h"\n',
    '#include "chrome/browser/ui/startup/startup_browser_creator.h"\n#include "chrome/browser/ui/zan/zan_switches.h"\n',
    "startup_browser_creator:zan_switches_include"
  );
  return replaceOnce(
    out,
    "  if (last_opened_profiles.empty() || was_windows_notification_launch) {\n",
    "  // ZAN_SINGLE_WINDOW_PROFILE_STARTUP: open only the last used profile; the\n" +
      "  // others load, restoring only their last session, when switched to.\n" +
      "  if (last_opened_profiles.empty() || was_windows_notification_launch ||\n" +
      "      zan::IsShellEnabled()) {\n",
    "startup_browser_creator:single_window_profile_startup"
  );
});

// A Route D member's first-window restore is decided by its window group
// (zan::PlanMemberRestore, crash-loop guard included), never implicitly,
// whether or not kRespectShouldTriggerSessionRestoreOnDesktop is enabled.
patchFile("chrome/browser/sessions/session_service.cc", "ZAN_MEMBER_RESTORE_OWNED_BY_GROUP", (src) => {
  const out = replaceOnce(
    src,
    '#include "chrome/browser/sessions/session_service.h"\n',
    '#include "chrome/browser/sessions/session_service.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"\n',
    "session_service:zan_hooks_include"
  );
  return replaceOnce(
    out,
    "bool ShouldTriggerSessionRestoreForBrowser(BrowserWindowInterface* browser) {\n",
    "bool ShouldTriggerSessionRestoreForBrowser(BrowserWindowInterface* browser) {\n" +
      "  // ZAN_MEMBER_RESTORE_OWNED_BY_GROUP\n" +
      "  if (zan::IsMemberBrowser(browser)) {\n    return false;\n  }\n",
    "session_service:member_restore_owned_by_group"
  );
});

patchFile("chrome/browser/prefs/BUILD.gn", "ZAN_PREFS_UTIL_ZAN_SWITCHES", (src) =>
  replaceOnce(
    src,
    '  deps = [\n    ":util",\n    "//base",\n',
    '  deps = [\n    ":util",\n    "//base",\n    # ZAN_PREFS_UTIL_ZAN_SWITCHES\n    "//chrome/browser/ui/zan:zan_switches",\n',
    "prefs_build_gn:util_impl_zan_switches"
  )
);

patchFile("chrome/browser/ui/startup/BUILD.gn", '"//chrome/browser/ui/zan:zan_hooks"', (src) => {
  let out = src;
  if (!out.includes('"//chrome/browser/ui/zan:crash_recovery"')) {
    out = replaceOnce(
      out,
      '    deps += [\n      ":startup_tab",\n      "//apps",',
      '    deps += [\n      ":startup_tab",\n      "//apps",\n      "//chrome/browser/ui/zan:crash_recovery",\n      "//chrome/browser/ui/zan:zan_switches",\n      "//chrome/browser/ui/zan:zan_hooks",',
      "startup_build_gn:crash_recovery_dep"
    );
  } else {
    out = replaceOnce(
      out,
      '      "//chrome/browser/ui/zan:zan_switches",',
      '      "//chrome/browser/ui/zan:zan_switches",\n      "//chrome/browser/ui/zan:zan_hooks",',
      "startup_build_gn:zan_hooks_dep"
    );
  }
  return out;
});

patchFile("chrome/browser/ui/startup/infobar_utils.cc", "ZAN_SUPPRESS_RECOVERY_PROMPTS_V3", (src) => {
  let out = src;
  if (!out.includes("ZAN_SUPPRESS_API_KEYS_INFOBAR")) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/startup/google_api_keys_infobar_delegate.h"',
      '#include "chrome/browser/ui/startup/google_api_keys_infobar_delegate.h"\n#include "chrome/browser/ui/zan/zan_switches.h"',
      "infobar_utils:include_zan_switches"
    );
    out = replaceOnce(
      out,
      "  if (!google_apis::HasAPIKeyConfigured()) {",
      "  if (!zan::IsShellEnabled() && !google_apis::HasAPIKeyConfigured()) {  // ZAN_SUPPRESS_API_KEYS_INFOBAR",
      "infobar_utils:suppress_api_keys"
    );
  }
  if (!out.includes('#include "chrome/browser/sessions/exit_type_service.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/zan/zan_switches.h"',
      '#include "chrome/browser/sessions/exit_type_service.h"\n#include "chrome/browser/ui/zan/zan_switches.h"',
      "infobar_utils:include_exit_type_service"
    );
  }
  // Zan hides Chromium's AppMenuButton in compact chrome; showing the upstream
  // SessionCrashedBubble hits CHECK(element) in AppMenuButton::GetAnchor on every
  // relaunch after an unclean exit (SIGKILL/crash), causing a permanent crash loop.
  // When suppressing the bubble, also acknowledge the crash via CrashedLock so
  // ExitTypeService and SessionService resume normal session persistence.
  const v2Snippet = [
    "  // ZAN_SUPPRESS_CRASH_BUBBLE_V2",
    "  const bool zan_has_unclean_exit =",
    "      !is_web_app && HasPendingUncleanExit(browser->GetProfile());",
    "  const bool zan_suppress_crash_bubble = zan::IsTopToolbarHiddenByDefault();",
    "  const bool should_display_bubble =",
    "      zan_has_unclean_exit && !zan_suppress_crash_bubble;",
    "  if (zan_has_unclean_exit && zan_suppress_crash_bubble) {",
    "    if (auto* exit_type_service =",
    "            ExitTypeService::GetInstanceForProfile(browser->GetProfile())) {",
    "      (void)exit_type_service->CreateCrashedLock();",
    "    }",
    "  }",
  ].join("\n");
  if (out.includes("ZAN_SUPPRESS_CRASH_BUBBLE_V1")) {
    out = replaceOnce(
      out,
      "  const bool should_display_bubble =\n      !is_web_app && !zan::IsShellEnabled() &&  // ZAN_SUPPRESS_CRASH_BUBBLE_V1\n      HasPendingUncleanExit(browser->GetProfile());",
      v2Snippet,
      "infobar_utils:upgrade_crash_bubble_v1_to_v2"
    );
  } else {
    out = replaceOnce(
      out,
      "  const bool should_display_bubble =\n      !is_web_app && HasPendingUncleanExit(browser->GetProfile());",
      v2Snippet,
      "infobar_utils:suppress_crash_bubble"
    );
  }
  return replaceOnce(out,
    "  if (base::FeatureList::IsEnabled(features::kSessionRestoreInfobar)) {",
    `  // ZAN_SUPPRESS_RECOVERY_PROMPTS_V3
  if (!(zan_suppress_crash_bubble && is_post_crash_launch) &&
      base::FeatureList::IsEnabled(features::kSessionRestoreInfobar)) {`,
    "infobar_utils:suppress_recovery_infobar");
});

patchFile("chrome/browser/ui/startup/startup_browser_creator_impl.cc", "ZAN_STARTUP_EMPTY_PLACEHOLDER_V1", (src) => {
  let out = src;
  if (!out.includes('#include "chrome/browser/ui/zan/zan_crash_recovery.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/startup/startup_browser_creator_impl.h"',
      '#include "chrome/browser/ui/startup/startup_browser_creator_impl.h"\n#include "chrome/browser/ui/zan/zan_crash_recovery.h"',
      "startup_browser_creator_impl:crash_recovery_include"
    );
  }
  if (!out.includes('#include "chrome/browser/ui/zan/zan_hooks.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/zan/zan_crash_recovery.h"',
      '#include "chrome/browser/ui/zan/zan_crash_recovery.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "content/public/browser/web_contents.h"',
      "startup_browser_creator_impl:zan_hooks_include"
    );
  }
  if (!out.includes("ZAN_NATIVE_CRASH_STARTUP")) {
    const anchor = "  SessionRestore::BehaviorBitmask restore_options =\n";
    out = replaceOnce(out, anchor, `  // ZAN_NATIVE_CRASH_STARTUP
  zan::CrashStartup zan_crash;
  if (is_post_crash_launch &&
      process_startup == chrome::startup::IsProcessStartup::kYes &&
      is_first_run_ == chrome::startup::IsFirstRun::kNo &&
      result.launch_result == LaunchResult::kNormally &&
      StartupTabProviderImpl().HasCommandLineTabs(
          *base::CommandLine::ForCurrentProcess(), cur_dir_) ==
          CommandLineTabsPresent::kNo) {
    zan_crash = zan::PlanCrashStartup(profile_, is_post_crash_launch,
                                      restore_tabbed_browser && !IsKioskModeEnabled());
  }
  if (zan_crash.restore) {
    behavior = BrowserOpenBehavior::SYNCHRONOUS_RESTORE;
    tabs.clear();  // Only the synthetic crash NTP can reach this branch.
  }

` + anchor, "startup_browser_creator_impl:crash_recovery");
  }
  out = replaceOnce(
    out,
    "  for (auto& tab : tabs) {",
    `  // ZAN_STARTUP_EMPTY_PLACEHOLDER_V1: skip synthetic empty-URL startup
  // sentinels emitted when Zan suppresses Chromium's default NTP; user-configured
  // startup URLs (including explicit chrome://newtab/) remain non-empty and untouched.
  for (auto& tab : tabs) {
    if (!process_headless_commands &&
        zan::ShouldSkipSyntheticStartupSentinel(
            browser, is_active_tab_overwrite == TabOverWrite::kYes,
            tab.url.is_empty())) {
      continue;
    }`,
    "startup_browser_creator_impl:empty_placeholder_skip_loop"
  );
  out = replaceOnce(
    out,
    `    if (!browser->GetTabStripModel()->count()) {
      chrome::AddTabAt(browser, GURL(), -1, true);
    } else {`,
    `    if (!browser->GetTabStripModel()->count()) {
      if (zan::ShouldUseEmptyPlaceholderForEmptyBrowser(browser)) {
        std::unique_ptr<content::WebContents> wc = content::WebContents::Create(
            content::WebContents::CreateParams(profile_));
        zan::MarkAsEmptyPlaceholderTab(wc.get());
        browser->GetTabStripModel()->AppendWebContents(std::move(wc),
                                                       /*foreground=*/true);
      } else {
        chrome::AddTabAt(browser, GURL(), -1, true);
      }
    } else {`,
    "startup_browser_creator_impl:empty_placeholder_fallback"
  );
  out = replaceOnce(
    out,
    `    return {StartupTabs({StartupTab(chrome::ChromeUINewTabURLAsGURL())}),
            launch_result};`,
    `    return {StartupTabs({StartupTab(
                zan::ShouldSuppressSyntheticStartupNtp()
                    ? GURL()
                    : chrome::ChromeUINewTabURLAsGURL())}),
            launch_result};`,
    "startup_browser_creator_impl:suppress_incognito_crash_ntp"
  );
  out = replaceOnce(
    out,
    `    if (prefs_tabs_originally_empty) {
      AppendTabs(provider.GetNewTabPageTabs(*command_line_, profile_), &tabs);
    }`,
    `    if (prefs_tabs_originally_empty &&
        !zan::ShouldSuppressSyntheticStartupNtp()) {
      AppendTabs(provider.GetNewTabPageTabs(*command_line_, profile_), &tabs);
    }`,
    "startup_browser_creator_impl:suppress_synthetic_ntp"
  );
  out = replaceOnce(
    out,
    `      (tabs.empty()
           ? StartupTabs({StartupTab(chrome::ChromeUINewTabURLAsGURL())})
           : tabs),`,
    `      (tabs.empty()
           ? StartupTabs({StartupTab(
                 zan::ShouldSuppressSyntheticStartupNtp()
                     ? GURL()
                     : chrome::ChromeUINewTabURLAsGURL())})
           : tabs),`,
    "startup_browser_creator_impl:suppress_empty_restore_ntp"
  );
  return out;
});

patchFile("chrome/browser/ui/views/frame/BUILD.gn", "ZAN_FRAME_DEPS_V6", (src) => {
  let out = src;
  if (!out.includes('"//chrome/browser/ui/zan",')) {
    out = replaceOnce(
      out,
      '    "//chrome/browser/ui/web_applications",\n    "//ui/base/dragdrop:types",',
      '    "//chrome/browser/ui/web_applications",\n    "//chrome/browser/ui/zan",\n    "//ui/base/dragdrop:types",',
      "frame_build_gn:zan_dep"
    );
  }
  const browserViewBlockV6 = `source_set("browser_view") {
  sources = [ "browser_view.cc" ]
  public_deps = [ ":browser_view_header" ]
  deps = [
    ":custom_corners_background",
    "//chrome/browser/ui/zan",`;
  const browserViewBlockWithZan = `source_set("browser_view") {
  sources = [ "browser_view.cc" ]
  public_deps = [ ":browser_view_header" ]
  deps = [
    "//chrome/browser/ui/zan",`;
  if (!out.includes(browserViewBlockV6)) {
    if (out.includes(browserViewBlockWithZan)) {
      out = replaceOnce(
        out,
        browserViewBlockWithZan,
        browserViewBlockV6,
        "frame_build_gn:upgrade_browser_view_v6_deps"
      );
    } else {
      out = replaceOnce(
        out,
        `source_set("browser_view") {
  sources = [ "browser_view.cc" ]
  public_deps = [ ":browser_view_header" ]
  deps = [`,
        browserViewBlockV6,
        "frame_build_gn:browser_view_zan_dep"
      );
    }
  }
  if (!out.includes("ZAN_FRAME_WIN_DEPS_V2")) {
    if (out.includes("ZAN_FRAME_WIN_DEPS")) {
      out = replaceOnce(
        out,
        '      # ZAN_FRAME_WIN_DEPS\n      "//chrome/browser/ui/zan:zan_switches",\n      "//ui/events",',
        '      # ZAN_FRAME_WIN_DEPS_V2\n      "//chrome/browser/ui/zan:zan_hooks",\n      "//chrome/browser/ui/zan:zan_switches",\n      "//ui/events",',
        "frame_build_gn:upgrade_win_impl_deps"
      );
    } else {
      out = replaceOnce(
        out,
        '  source_set("browser_frame_view_win_impl") {\n    sources = [ "browser_frame_view_win.cc" ]\n    public_deps = [ ":browser_frame_view_win" ]\n\n    deps = [',
        '  source_set("browser_frame_view_win_impl") {\n    sources = [ "browser_frame_view_win.cc" ]\n    public_deps = [ ":browser_frame_view_win" ]\n\n    deps = [\n      # ZAN_FRAME_WIN_DEPS_V2\n      "//chrome/browser/ui/zan:zan_hooks",\n      "//chrome/browser/ui/zan:zan_switches",\n      "//ui/events",',
        "frame_build_gn:win_impl_deps"
      );
    }
  }
  if (out.includes("# ZAN_FRAME_DEPS_V5")) {
    out = replaceOnce(
      out,
      '    # ZAN_FRAME_DEPS_V5\n    "//chrome/browser/ui/zan:zan_hooks",',
      '    # ZAN_FRAME_DEPS_V6\n    "//chrome/browser/ui/zan:zan_hooks",',
      "frame_build_gn:upgrade_marker_v5_to_v6"
    );
  } else if (out.includes("# ZAN_FRAME_DEPS_V4")) {
    out = replaceOnce(
      out,
      '    # ZAN_FRAME_DEPS_V4\n    "//chrome/browser/ui/zan:zan_hooks",',
      '    # ZAN_FRAME_DEPS_V6\n    "//chrome/browser/ui/zan:zan_hooks",',
      "frame_build_gn:upgrade_marker_v4_to_v6"
    );
  } else if (out.includes("# ZAN_FRAME_DEPS_V3")) {
    out = replaceOnce(
      out,
      '    # ZAN_FRAME_DEPS_V3\n    "//chrome/browser/ui/zan:zan_hooks",',
      '    # ZAN_FRAME_DEPS_V6\n    "//chrome/browser/ui/zan:zan_hooks",\n    "//chrome/browser/ui/zan:zan_inset_corners",',
      "frame_build_gn:upgrade_marker_v3_to_v6"
    );
  } else if (out.includes("# ZAN_FRAME_DEPS_V2")) {
    out = replaceOnce(
      out,
      '    # ZAN_FRAME_DEPS_V2\n    "//chrome/browser/ui/zan:zan_hooks",',
      '    # ZAN_FRAME_DEPS_V6\n    "//chrome/browser/ui/zan:zan_hooks",\n    "//chrome/browser/ui/zan:zan_inset_corners",',
      "frame_build_gn:upgrade_marker_v2_to_v6"
    );
  } else {
    out = replaceOnce(
      out,
      'source_set("multi_contents_view_impl") {\n  sources = [ "multi_contents_view.cc" ]\n  public_deps = [ ":multi_contents_view" ]\n  deps = [',
      'source_set("multi_contents_view_impl") {\n  sources = [ "multi_contents_view.cc" ]\n  public_deps = [ ":multi_contents_view" ]\n  deps = [\n    # ZAN_FRAME_DEPS_V6\n    "//chrome/browser/ui/zan:zan_hooks",\n    "//chrome/browser/ui/zan:zan_inset_corners",',
      "frame_build_gn:multi_contents_view_deps"
    );
  }
  const tabbedLayoutEnd = '}\n\nsource_set("browser_frame_view") {';
  out = replaceOnce(out, tabbedLayoutEnd,
      '  deps += [ "//chrome/browser/ui/zan:zan_switches" ]\n' + tabbedLayoutEnd,
      "frame_build_gn:flyout_shadow_policy");
  return out;
});

patchFile("chrome/browser/ui/views/frame/vertical_tab_strip_region_view.h", "LayoutZanSidebar(", (src) =>
  replaceOnce(src, "  ShadowFrameView* shadow_frame()", "  void LayoutZanSidebar(int allocated_width);\n  ShadowFrameView* shadow_frame()", "vts:layout_declaration"));

patchFile("chrome/browser/ui/views/frame/layout/browser_view_tabbed_layout_impl.h", "bool fully_expanded", (src) =>
  replaceOnce(src, "HorizontalLayout CalculateHorizontalLayout(BrowserLayoutParams& params) const;",
    "HorizontalLayout CalculateHorizontalLayout(BrowserLayoutParams& params, bool fully_expanded = false) const;",
    "tabbed_layout:expanded_allocation_declaration"));

patchFile("chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc", "ZAN_VTS_MEMBER_BROWSER_V7", (src) => {
  let out = src;
  if (!out.includes("kZanExpandOnHoverShadowElevation")) {
    out = replaceOnce(
      out,
      `constexpr ShadowFrameView::ShadowAlpha kExpandOnHoverShadowAlpha(
    {.light_key = 0.3,
     .light_ambient = 0.0,
     .dark_key = 0.6,
     .dark_ambient = 0.0});`,
      `constexpr ShadowFrameView::ShadowAlpha kExpandOnHoverShadowAlpha(
    {.light_key = 0.3,
     .light_ambient = 0.0,
     .dark_key = 0.6,
     .dark_ambient = 0.0});
// Zen-calibrated floating card shadow (--zen-big-shadow parity); leaves
// Chromium's upstream kExpandOnHoverShadowElevation = 4 untouched for
// --disable-zan-shell.
constexpr int kZanExpandOnHoverShadowElevation = 12;
constexpr ShadowFrameView::ShadowAlpha kZanExpandOnHoverShadowAlpha(
    {.light_key = 0.22,
     .light_ambient = 0.10,
     .dark_key = 0.55,
     .dark_ambient = 0.22});`,
      "vts:v5_flyout_shadow_constants"
    );
  }
  if (!out.includes("zan::IsShellEnabled() ? kZanExpandOnHoverShadowElevation")) {
    out = replaceOnce(
      out,
      `  shadow_frame_ = AddChildView(std::make_unique<ShadowFrameView>(
      kExpandOnHoverShadowElevation, kExpandOnHoverShadowAlpha));`,
      `  shadow_frame_ = AddChildView(std::make_unique<ShadowFrameView>(
      zan::IsShellEnabled() ? kZanExpandOnHoverShadowElevation
                            : kExpandOnHoverShadowElevation,
      zan::IsShellEnabled() ? kZanExpandOnHoverShadowAlpha
                            : kExpandOnHoverShadowAlpha));`,
      "vts:v5_flyout_shadow_ctor"
    );
  }
  if (!out.includes('#include "chrome/browser/ui/zan/zan_shell_view.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/views/frame/shadow_frame_view.h"',
      '#include "chrome/browser/ui/views/frame/shadow_frame_view.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "chrome/browser/ui/zan/zan_shell_view.h"\n#include "chrome/browser/ui/zan/zan_switches.h"\n#include "chrome/browser/ui/zan/zan_win_layout_policy.h"',
      "vts:includes"
    );
  } else {
    if (!out.includes('#include "chrome/browser/ui/zan/zan_hooks.h"')) {
      out = replaceOnce(
        out,
        '#include "chrome/browser/ui/zan/zan_shell_view.h"',
        '#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "chrome/browser/ui/zan/zan_shell_view.h"',
        "vts:include_zan_hooks"
      );
    }
    if (!out.includes('#include "chrome/browser/ui/zan/zan_win_layout_policy.h"')) {
      out = replaceOnce(
        out,
        '#include "chrome/browser/ui/zan/zan_switches.h"',
        '#include "chrome/browser/ui/zan/zan_switches.h"\n#include "chrome/browser/ui/zan/zan_win_layout_policy.h"',
        "vts:include_zan_win_layout_policy"
      );
    }
  }
  if (!out.includes('#include "ui/views/event_monitor.h"')) {
    out = replaceOnce(
      out,
      '#include "ui/events/event.h"',
      '#include <map>\n#include "base/logging.h"\n#include "base/no_destructor.h"\n#include "base/timer/timer.h"\n#include "build/build_config.h"\n#include "ui/events/event.h"\n#include "ui/events/event_observer.h"\n#include "ui/views/background.h"\n#include "ui/views/event_monitor.h"',
      "vts:v4_flyout_includes"
    );
  }

  const metadata = '#include "ui/base/metadata/metadata_impl_macros.h"';
  out = replaceOnce(out, metadata,
    '#include "base/auto_reset.h"\n#include "ui/base/metadata/metadata_header_macros.h"\n' + metadata,
    "vts:resize_metadata_headers");

  const zanVtsHelperClass = `// ZAN_VTS_HELPER_V9: Bridges Space frame color to resize_area_ and provides
// Zen-calibrated 0ms leading-edge hover reveal, windowed left-edge crossing
// reveal (_getCrossedEdge parity), and 150ms debounced flyout exit using the
// laid-out floating card + Zen outside-leading-edge keep-alive zone.
bool ZanSidebarCanFloat(BrowserView* view,
                        tabs::VerticalTabStripStateController* state) {
  if (!view->browser_widget() || !view->IsFullscreen() ||
      !zan::IsShellEnabled() || !view->GetIsNormalType()) {
    return state->IsCollapsed();
  }
  return zan::CanFloatSidebarInFullscreen(view->browser());
}

class ZanSidebarResizeArea : public views::ResizeArea {
  METADATA_HEADER(ZanSidebarResizeArea, views::ResizeArea)

 public:
  explicit ZanSidebarResizeArea(VerticalTabStripRegionView* owner)
      : views::ResizeArea(owner), owner_(owner) {}

  bool OnMousePressed(const ui::MouseEvent& event) override {
    if (!views::ResizeArea::OnMousePressed(event))
      return false;
    BeginGesture();
    return true;
  }

  void OnMouseReleased(const ui::MouseEvent& event) override {
    views::ResizeArea::OnMouseReleased(event);
    gesture_active_ = false;
  }

  void OnGestureEvent(ui::GestureEvent* event) override {
    if (event->type() == ui::EventType::kGestureTapDown ||
        (!gesture_active_ && event->type() == ui::EventType::kGestureScrollBegin))
      BeginGesture();
    views::ResizeArea::OnGestureEvent(event);
    if (event->type() == ui::EventType::kGestureEnd)
      gesture_active_ = false;
  }

  void OnMouseCaptureLost() override {
    if (!floating_origin_) {
      views::ResizeArea::OnMouseCaptureLost();
    } else if (gesture_active_ && is_resizing()) {
      base::AutoReset<bool> reset(&finishing_capture_loss_, true);
      views::ResizeArea::OnMouseCaptureLost();
    }
    gesture_active_ = false;
  }

  // Keyboard changes are one event. A pointer gesture keeps its starting mode
  // and displayed width even when the card begins hiding or its window moves.
  std::optional<int> FloatingOrigin() const {
    return gesture_active_ ? floating_origin_ : CurrentFloatingOrigin();
  }
  bool finishing_capture_loss() const { return finishing_capture_loss_; }

  bool HasResizeMovement(int delta) {
    if (!gesture_active_)
      return delta != 0;
    if (!finishing_capture_loss_ && delta != 0)
      moved_ = true;
    return moved_;
  }

 private:
  std::optional<int> CurrentFloatingOrigin() const {
    if (!zan::IsShellEnabled())
      return std::nullopt;
    auto* shell = static_cast<zan::ZanShellView*>(owner_->GetViewByID(zan::kZanShellViewId));
    if (!shell || !shell->GetVisible() ||
        !(owner_->is_expanded_on_hover() || shell->flyout_layout_active()))
      return std::nullopt;
    return shell->width() + kResizeAreaWidth - ${flyoutExtraPadding};
  }

  void BeginGesture() {
    moved_ = false;
    floating_origin_ = CurrentFloatingOrigin();
    gesture_active_ = true;
  }

  raw_ptr<VerticalTabStripRegionView> owner_;
  std::optional<int> floating_origin_;
  bool gesture_active_ = false;
  bool finishing_capture_loss_ = false;
  bool moved_ = false;
};

BEGIN_METADATA(ZanSidebarResizeArea)
END_METADATA

class ZanVtsHelper : public ui::EventObserver {
 public:
  ZanVtsHelper(VerticalTabStripRegionView* vts,
               BrowserView* browser_view,
               views::ResizeArea* resize_area,
               tabs::VerticalTabStripStateController* state_controller,
               base::RepeatingCallback<bool()> is_expanded_cb,
               base::RepeatingClosure try_expand_cb,
               base::RepeatingClosure try_collapse_cb,
               base::RepeatingCallback<void(bool)> dismiss_hover_cb)
      : vts_(vts),
        browser_view_(browser_view),
        resize_area_(resize_area),
        state_controller_(state_controller),
        is_expanded_cb_(std::move(is_expanded_cb)),
        try_expand_cb_(std::move(try_expand_cb)),
        try_collapse_cb_(std::move(try_collapse_cb)),
        dismiss_hover_cb_(std::move(dismiss_hover_cb)) {}
  ZanVtsHelper(const ZanVtsHelper&) = delete;
  ZanVtsHelper& operator=(const ZanVtsHelper&) = delete;
  ~ZanVtsHelper() override { Stop(); }

  void Start(gfx::NativeWindow native_window) {
    Stop();
    if (!browser_view_ || !zan::IsShellEnabled()) {
      return;
    }
    frame_color_token_ = zan::RegisterFrameColorChangedCallback(
        browser_view_->browser(),
        base::BindRepeating(&ZanVtsHelper::ApplyFrameColor,
                            base::Unretained(this)));
    ApplyFrameColor();
    if (native_window && !zan::IsMemberBrowser(browser_view_->browser())) {
      edge_monitor_ = views::EventMonitor::CreateWindowMonitor(
          this, native_window,
          {ui::EventType::kMouseEntered, ui::EventType::kMouseMoved,
           ui::EventType::kMouseExited, ui::EventType::kMousePressed,
           ui::EventType::kMouseReleased});
    }
  }

  void Stop() {
    edge_hover_timer_.Stop();
    flyout_exit_timer_.Stop();
    outside_since_.reset();
    edge_monitor_.reset();
    if (frame_color_token_ != 0 && browser_view_) {
      zan::UnregisterFrameColorChangedCallback(browser_view_->browser(),
                                               frame_color_token_);
      frame_color_token_ = 0;
    }
  }

  void ApplyFrameColor() {
    if (!resize_area_ || !browser_view_ || !zan::IsShellEnabled()) {
      return;
    }
    if (auto argb = zan::GetFrameColorForBrowser(browser_view_->browser())) {
      const SkColor c = static_cast<SkColor>(*argb);
      const auto* shell = static_cast<const zan::ZanShellView*>(
          vts_->GetViewByID(zan::kZanShellViewId));
      resize_area_->SetBackground(shell && shell->flyout_layout_active()
                                      ? nullptr : views::CreateSolidBackground(c));
      resize_area_->SchedulePaint();
      if (!zan::IsMemberBrowser(browser_view_->browser())) {
        browser_view_->SetBackground(views::CreateSolidBackground(c));
        browser_view_->SchedulePaint();
      }
    }
  }

  void StartFlyoutExitPoll() {
    outside_since_.reset();
    if (!flyout_exit_timer_.IsRunning()) {
      flyout_exit_timer_.Start(
          FROM_HERE, base::Milliseconds(50),
          base::BindRepeating(&ZanVtsHelper::CheckFlyoutExit,
                              base::Unretained(this)));
    }
  }

  void StopFlyoutExitPoll() {
    flyout_exit_timer_.Stop();
    outside_since_.reset();
  }

  void ResetHoverTimers() {
    edge_hover_timer_.Stop();
    flyout_exit_timer_.Stop();
    outside_since_.reset();
  }

  void SyncFullscreenMode(zan::SidebarWindowMode mode) {
    if (fullscreen_mode_ != mode) {
      fullscreen_mode_ = mode;
      ResetHoverTimers();
      dismiss_hover_cb_.Run(mode == zan::SidebarWindowMode::kWindowed);
    }
  }

  void OnEvent(const ui::Event& event) override {
    if (!zan::IsShellEnabled() || !browser_view_ || !state_controller_ ||
        zan::IsMemberBrowser(browser_view_->browser()) ||
        !ZanSidebarCanFloat(browser_view_, state_controller_) ||
        !state_controller_->IsExpandOnHoverEnabled() ||
        is_expanded_cb_.Run() || !vts_->GetWidget() ||
        !vts_->GetWidget()->ShouldPaintAsActive()) {
      edge_hover_timer_.Stop();
      return;
    }
    if (!event.IsLocatedEvent()) {
      return;
    }
    // EventMonitorMac delivers window-local coordinates in root_location()
    // while EventMonitorAura normalizes root_location() to screen coordinates.
    gfx::Point pt = event.AsLocatedEvent()->root_location();
#if BUILDFLAG(IS_MAC)
    views::View::ConvertPointFromWidget(browser_view_, &pt);
#else
    views::View::ConvertPointFromScreen(browser_view_, &pt);
#endif
    const bool btn_down =
        ((event.flags() & (ui::EF_LEFT_MOUSE_BUTTON | ui::EF_RIGHT_MOUSE_BUTTON |
                           ui::EF_MIDDLE_MOUSE_BUTTON)) != 0) ||
        vts_->GetWidget()->IsMouseButtonDown();
    const ui::EventType ev_type = event.type();
    const bool is_fullscreen = vts_->GetWidget()->IsFullscreen();
    const bool is_max_or_fs = vts_->GetWidget()->IsMaximized() || is_fullscreen;
    if (ev_type == ui::EventType::kMouseExited) {
      edge_hover_timer_.Stop();
      if (zan::IsLeadingEdgeExitReveal(pt.x(), pt.y(), browser_view_->width(),
                                       browser_view_->height(), btn_down,
                                       base::i18n::IsRTL(), is_max_or_fs)) {
        try_expand_cb_.Run();
      }
      return;
    }
    const bool allow_slop = edge_hover_timer_.IsRunning();
    if (zan::IsPointInLeadingEdgeTrigger(pt.x(), pt.y(), browser_view_->width(),
                                         browser_view_->height(), btn_down,
                                         base::i18n::IsRTL(), is_max_or_fs,
                                         allow_slop, is_fullscreen)) {
      if (zan::kZanLeftEdgeHoverDwellMs <= 0) {
        edge_hover_timer_.Stop();
        try_expand_cb_.Run();
      } else if (!edge_hover_timer_.IsRunning()) {
        edge_hover_timer_.Start(
            FROM_HERE, base::Milliseconds(zan::kZanLeftEdgeHoverDwellMs),
            base::BindOnce(&ZanVtsHelper::TriggerFlyoutIfStillInEdge,
                           base::Unretained(this)));
      }
    } else {
      edge_hover_timer_.Stop();
    }
  }

  bool IsCursorInKeepAliveZone() const {
    const gfx::Point cursor = display::Screen::Get()->GetCursorScreenPoint();
    if (resize_area_->is_resizing() ||
        (resize_area_->GetVisible() && resize_area_->GetBoundsInScreen().Contains(cursor))) {
      return true;
    }
    const gfx::Rect r = vts_->GetBoundsInScreen();
    const auto* card_view = vts_->GetViewByID(zan::kZanShellViewId);
    gfx::Rect card_rect;
    if (card_view && card_view->GetVisible()) {
      card_rect = gfx::IntersectRects(r, card_view->GetBoundsInScreen());
    } else {
      const int v_inset = zan::FlyoutWindowInset(
          vts_->GetWidget() && vts_->GetWidget()->IsFullscreen(), false);
      card_rect = gfx::Rect(r.x(), r.y() + v_inset, r.width(),
                            std::max(0, r.height() - 2 * v_inset));
    }
    const gfx::Rect win_rect =
        browser_view_ ? browser_view_->GetBoundsInScreen() : r;
    const auto* widget = vts_->GetWidget();
    const bool is_max_or_fs =
        widget && (widget->IsMaximized() || widget->IsFullscreen());
    const bool window_active = widget && widget->ShouldPaintAsActive();
    return zan::IsPointInFlyoutKeepAliveZone(
        cursor.x(), cursor.y(), card_rect.x(), card_rect.y(), card_rect.width(),
        card_rect.height(), r.y(), r.height(), win_rect.x(), win_rect.width(),
        base::i18n::IsRTL(), is_max_or_fs, window_active);
  }

 private:
  void TriggerFlyoutIfStillInEdge() {
    if (!zan::IsShellEnabled() || !browser_view_ || !state_controller_ ||
        !ZanSidebarCanFloat(browser_view_, state_controller_) ||
        !state_controller_->IsExpandOnHoverEnabled() ||
        is_expanded_cb_.Run() || !vts_->GetWidget() ||
        !vts_->GetWidget()->ShouldPaintAsActive()) {
      return;
    }
    gfx::Point pt = display::Screen::Get()->GetCursorScreenPoint();
    views::View::ConvertPointFromScreen(browser_view_, &pt);
    const bool is_fullscreen = vts_->GetWidget()->IsFullscreen();
    const bool is_max_or_fs = vts_->GetWidget()->IsMaximized() || is_fullscreen;
    if (zan::IsPointInLeadingEdgeTrigger(
            pt.x(), pt.y(), browser_view_->width(), browser_view_->height(),
            /*has_mouse_button_down=*/false, base::i18n::IsRTL(), is_max_or_fs,
            /*allow_outer_slop=*/true, is_fullscreen)) {
      try_expand_cb_.Run();
    }
  }

  void CheckFlyoutExit() {
    if (!state_controller_ || !ZanSidebarCanFloat(browser_view_, state_controller_) ||
        !is_expanded_cb_.Run()) {
      StopFlyoutExitPoll();
      return;
    }
    if (IsCursorInKeepAliveZone()) {
      outside_since_.reset();
      return;
    }
    const base::TimeTicks now = base::TimeTicks::Now();
    if (!outside_since_) {
      outside_since_ = now;
      return;
    }
    if (now - *outside_since_ >=
        base::Milliseconds(zan::kZanFlyoutExitDebounceMs)) {
      outside_since_.reset();
      try_collapse_cb_.Run();
      if (!is_expanded_cb_.Run()) {
        StopFlyoutExitPoll();
      }
    }
  }

  raw_ptr<VerticalTabStripRegionView> vts_;
  raw_ptr<BrowserView> browser_view_;
  raw_ptr<views::ResizeArea> resize_area_;
  raw_ptr<tabs::VerticalTabStripStateController> state_controller_;
  base::RepeatingCallback<bool()> is_expanded_cb_;
  base::RepeatingClosure try_expand_cb_;
  base::RepeatingClosure try_collapse_cb_;
  base::RepeatingCallback<void(bool)> dismiss_hover_cb_;
  zan::SidebarWindowMode fullscreen_mode_ = zan::SidebarWindowMode::kWindowed;
  uint64_t frame_color_token_ = 0;
  std::unique_ptr<views::EventMonitor> edge_monitor_;
  base::OneShotTimer edge_hover_timer_;
  base::RepeatingTimer flyout_exit_timer_;
  std::optional<base::TimeTicks> outside_since_;
};

std::map<VerticalTabStripRegionView*, std::unique_ptr<ZanVtsHelper>>&
ZanVtsHelpers() {
  static base::NoDestructor<
      std::map<VerticalTabStripRegionView*, std::unique_ptr<ZanVtsHelper>>>
      map;
  return *map;
}`;

  if (!out.includes("ZAN_VTS_HELPER_V9")) {
    const prevHelperRe = /\/\/ ZAN_VTS_HELPER_V[45678]:[\s\S]*?std::map<VerticalTabStripRegionView\*, std::unique_ptr<ZanVtsHelper>>&[\s\S]*?return \*map;\n\}/;
    if (prevHelperRe.test(out)) {
      out = out.replace(prevHelperRe, zanVtsHelperClass);
    } else {
      out = replaceOnce(
        out,
        "constexpr int kKeyboardResizeWidth = 50;",
        `constexpr int kKeyboardResizeWidth = 50;\n\n${zanVtsHelperClass}`,
        "vts:v9_helper_class"
      );
    }
  }

  out = replaceOnce(out, "std::make_unique<views::ResizeArea>(this)",
      "std::make_unique<ZanSidebarResizeArea>(this)", "vts:ignore_capture_loss_before_drag");

  const zanShellMountBlock = `  if (zan::IsShellEnabled()) {
    if (!zan::IsMemberBrowser(browser_view->browser())) {
      auto* zan_shell = AddChildView(std::make_unique<zan::ZanShellView>(
          browser_view->browser(), state_controller_, this));
      zan_shell->SetProperty(views::kViewIgnoredByLayoutKey, true);
    } else {
      zan::RegisterMemberShellPromoter(
          browser_view->browser(),
          base::BindOnce(
              [](VerticalTabStripRegionView* vts,
                 BrowserWindowInterface* browser,
                 tabs::VerticalTabStripStateController* sc) {
                auto* zan_shell = vts->AddChildView(
                    std::make_unique<zan::ZanShellView>(browser, sc, vts));
                zan_shell->SetProperty(views::kViewIgnoredByLayoutKey, true);
                if (auto it = ZanVtsHelpers().find(vts);
                    it != ZanVtsHelpers().end() && vts->GetWidget()) {
                  it->second->Start(vts->GetWidget()->GetNativeWindow());
                }
                vts->SetVisible(true);
                vts->InvalidateLayout();
              },
              base::Unretained(this), browser_view->browser(),
              state_controller_));
    }
  }`;

  if (!out.includes("std::make_unique<zan::ZanShellView>(")) {
    out = replaceOnce(
      out,
      "  shadow_frame_ = AddChildView(std::make_unique<ShadowFrameView>(",
      `${zanShellMountBlock}\n\n  shadow_frame_ = AddChildView(std::make_unique<ShadowFrameView>(`,
      "vts:add_zan_shell"
    );
  } else if (!out.includes("zan::RegisterMemberShellPromoter(")) {
    if (out.includes("  if (zan::IsShellEnabled()) {\n    auto* zan_shell = AddChildView(std::make_unique<zan::ZanShellView>(")) {
      out = replaceOnce(
        out,
        `  if (zan::IsShellEnabled()) {\n    auto* zan_shell = AddChildView(std::make_unique<zan::ZanShellView>(\n        browser_view->browser(), state_controller_));\n    zan_shell->SetProperty(views::kViewIgnoredByLayoutKey, true);\n  }`,
        zanShellMountBlock,
        "vts:upgrade_shell_v1_to_v4"
      );
    } else {
      out = replaceOnce(
        out,
        `  if (zan::IsShellEnabled() && !zan::IsMemberBrowser(browser_view->browser())) {\n    auto* zan_shell = AddChildView(std::make_unique<zan::ZanShellView>(\n        browser_view->browser(), state_controller_, this));\n    zan_shell->SetProperty(views::kViewIgnoredByLayoutKey, true);\n  }`,
        zanShellMountBlock,
        "vts:upgrade_shell_v2_to_v4"
      );
    }
  } else if (!out.includes("it->second->Start(vts->GetWidget()->GetNativeWindow());")) {
    out = replaceOnce(
      out,
      `                zan_shell->SetProperty(views::kViewIgnoredByLayoutKey, true);
                vts->SetVisible(true);`,
      `                zan_shell->SetProperty(views::kViewIgnoredByLayoutKey, true);
                if (auto it = ZanVtsHelpers().find(vts);
                    it != ZanVtsHelpers().end() && vts->GetWidget()) {
                  it->second->Start(vts->GetWidget()->GetNativeWindow());
                }
                vts->SetVisible(true);`,
      "vts:upgrade_promoter_v3_to_v4"
    );
  }

  if (!out.includes("ZanVtsHelpers().erase(this);")) {
    out = replaceOnce(
      out,
      "VerticalTabStripRegionView::~VerticalTabStripRegionView() {",
      `VerticalTabStripRegionView::~VerticalTabStripRegionView() {
  ZanVtsHelpers().erase(this);`,
      "vts:v4_dtor_erase_helper"
    );
  }

  if (!out.includes("ZanVtsHelpers()[this]")) {
    out = replaceOnce(
      out,
      `  if (GetFocusManager()) {
    GetFocusManager()->AddFocusChangeListener(&focus_listener_);
  }
}`,
      `  if (GetFocusManager()) {
    GetFocusManager()->AddFocusChangeListener(&focus_listener_);
  }
  if (zan::IsShellEnabled() && GetWidget()) {
    auto helper = std::make_unique<ZanVtsHelper>(
        this, browser_view(), resize_area_, state_controller_,
        base::BindRepeating(
            [](VerticalTabStripRegionView* self) {
              return self->is_expanded_on_hover_;
            },
            base::Unretained(this)),
        base::BindRepeating(
            [](VerticalTabStripRegionView* self) {
              VLOG(1) << "Zan leading-edge reveal: collapse-button latch="
                      << self->suppress_expand_on_hover_ << " focus in region="
                      << (self->GetFocusManager() &&
                          self->Contains(
                              self->GetFocusManager()->GetFocusedView()))
                      << " locks=" << self->force_collapse_lock_count_ << "/"
                      << self->keep_current_state_lock_count_;
              auto* shell = static_cast<zan::ZanShellView*>(
                  self->GetViewByID(zan::kZanShellViewId));
              if (!shell || shell->GetFlyoutWindowInset() == 0) {
                return;
              }
              if (!self->state_controller_->ShouldDisplayVerticalTabs() ||
                  !ZanSidebarCanFloat(self->browser_view(), self->state_controller_) ||
                  !self->state_controller_->IsExpandOnHoverEnabled() ||
                  self->force_collapse_lock_count_ > 0 ||
                  self->keep_current_state_lock_count_ > 0 ||
                  self->is_expanded_on_hover_) {
                return;
              }
              if (self->GetWidget() &&
                  !self->GetWidget()->ShouldPaintAsActive()) {
                return;
              }
              // Upstream holds off hover-expand after a collapse until the
              // pointer leaves its collapse button, and only re-checks on
              // mouse events over the region. The Zan shell hides that button
              // and collapses the region to 0 DIP, so nothing would ever
              // release the latch. A pointer on the leading edge has left the
              // button: release it here, for this entry only.
              self->suppress_expand_on_hover_ = false;
              self->AnimateExpandOnHover(/*expand=*/true);
            },
            base::Unretained(this)),
        base::BindRepeating(
            &VerticalTabStripRegionView::UpdateExpandOnHoverState,
            base::Unretained(this), /*hovered=*/false),
        base::BindRepeating([](VerticalTabStripRegionView* self, bool windowed) {
          self->ResetExpandOnHoverTimers();
          self->expand_on_hover_start_time_.reset();
          auto* animations =
              BrowserAnimationController::From(self->browser_view()->browser());
          const auto group = TabStripAnimations::kVerticalTabStrip;
          const auto motion = animations->GetCurrentMotion(group);
          const bool hovered = self->is_expanded_on_hover_;
          self->is_expanded_on_hover_ = false;
          // Hover motions implicitly return kTabStripWidth to zero. Restore
          // its expanded endpoint before laying out a pinned window again.
          if (windowed && !self->target_collapse_state_.collapsed &&
              !self->state_controller_->IsCollapsed() &&
              motion != TabStripAnimations::kExpand &&
              motion != TabStripAnimations::kCollapse &&
              (hovered || animations->GetCurrentValue(
                              group, TabStripAnimations::kTabStripWidth) != 1.0)) {
            animations->Reset(group, TabStripAnimations::kExpand);
          } else if (hovered || motion == TabStripAnimations::kCollapseOnHover ||
                     motion == TabStripAnimations::kExpandOnHover) {
            animations->Reset(group, TabStripAnimations::kCollapseOnHover);
          }
        }, base::Unretained(this)));
    helper->Start(GetWidget()->GetNativeWindow());
    ZanVtsHelpers()[this] = std::move(helper);
  }
}`,
      "vts:v4_added_to_widget"
    );
    out = replaceOnce(
      out,
      `void VerticalTabStripRegionView::RemovedFromWidget() {`,
      `void VerticalTabStripRegionView::RemovedFromWidget() {
  ZanVtsHelpers().erase(this);`,
      "vts:v4_removed_from_widget"
    );
  }

  const oldHitBlock = `  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    if (zan_shell->GetVisible()) {
      if (point.y() < zan_shell->reserved_top_caption_height()) {
        return true;
      }
      if (IsHitInView(zan_shell, point)) {
        return false;
      }
    }
  }`;

  const newHitBlock = `  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    if (zan_shell->GetVisible()) {
      if (point.y() < zan_shell->reserved_top_caption_height()) {
        return true;
      }
      if (IsHitInView(zan_shell, point)) {
        gfx::Point point_in_shell = point;
        views::View::ConvertPointToTarget(this, zan_shell, &point_in_shell);
        return zan_shell->IsPointInDraggableRegion(point_in_shell);
      }
    }
  }`;

  if (!out.includes("IsPointInDraggableRegion")) {
    if (out.includes(oldHitBlock)) {
      out = replaceOnce(out, oldHitBlock, newHitBlock, "vts:upgrade_draggable_region");
    } else {
      out = replaceOnce(
        out,
        "  if (resize_area_->GetVisible() && IsHitInView(resize_area_, point)) {\n    return false;\n  }",
        `  if (resize_area_->GetVisible() && IsHitInView(resize_area_, point)) {
    return false;
  }

${newHitBlock}`,
        "vts:caption_hit_test"
      );
    }
  }

  // ZAN_VTS_MEMBER_BROWSER_V7: 0 DIP collapsed width (Arc/Zen full hide + 0px-reflow flyout),
  // smooth left-edge slide without <80 DIP pop, rounded trailing flyout card + soft shadow,
  // page-inset leading-edge hover reveal with windowed border slop,
  // Space-colored BrowserView backdrop, and zero-width Route D member browsers.
  const v7MinAndPref = `gfx::Size VerticalTabStripRegionView::GetMinimumSize() const {
  if (zan::IsMemberBrowser(browser_view()->browser())) {  // ZAN_VTS_MEMBER_BROWSER_V7
    return gfx::Size(0, 0);
  }
  auto min_size = BaseTabStripRegionView::GetMinimumSize();
  const int collapsed_w =
      zan::IsShellEnabled() ? 0 : tabs::kVerticalTabStripCollapsedWidth;
  min_size.set_width((state_controller_->IsCollapsed() || IsAnimatingSize())
                         ? collapsed_w
                         : tabs::kVerticalTabStripUncollapsedMinWidth);
  return min_size;
}

gfx::Size VerticalTabStripRegionView::CalculatePreferredSize(
    const views::SizeBounds& available_size) const {
  if (zan::IsMemberBrowser(browser_view()->browser())) {
    return gfx::Size(0, 0);
  }
  auto size = BaseTabStripRegionView::CalculatePreferredSize(available_size);
  const auto* controller =
      BrowserAnimationController::From(browser_view()->browser());
  const auto motion =
      controller->GetCurrentMotion(TabStripAnimations::kVerticalTabStrip);
  const int collapsed_w =
      zan::IsShellEnabled() ? 0 : tabs::kVerticalTabStripCollapsedWidth;
  const int expand_amount =
      std::max(0, target_collapse_state_.uncollapsed_width - collapsed_w);
  const double expand_percent =
      *controller->GetCurrentValue(TabStripAnimations::kVerticalTabStrip,
                                   TabStripAnimations::kTabStripWidth);
  size.set_width(collapsed_w +
                 (motion == TabStripAnimations::kExpand
                      ? std::floor<double>
                      : std::ceil<double>)(expand_amount * expand_percent));
  return size;
}`;

  const oldV6MinAndPref = v7MinAndPref.replace("ZAN_VTS_MEMBER_BROWSER_V7", "ZAN_VTS_MEMBER_BROWSER_V6");
  const oldV5MinAndPref = v7MinAndPref.replace("ZAN_VTS_MEMBER_BROWSER_V7", "ZAN_VTS_MEMBER_BROWSER_V5");
  const oldV4MinAndPref = v7MinAndPref.replace("ZAN_VTS_MEMBER_BROWSER_V7", "ZAN_VTS_MEMBER_BROWSER_V4");

  const oldMinPrefBase = `gfx::Size VerticalTabStripRegionView::GetMinimumSize() const {
  auto min_size = BaseTabStripRegionView::GetMinimumSize();
  min_size.set_width((state_controller_->IsCollapsed() || IsAnimatingSize())
                         ? tabs::kVerticalTabStripCollapsedWidth
                         : tabs::kVerticalTabStripUncollapsedMinWidth);
  return min_size;
}

gfx::Size VerticalTabStripRegionView::CalculatePreferredSize(
    const views::SizeBounds& available_size) const {
  auto size = BaseTabStripRegionView::CalculatePreferredSize(available_size);
  const auto* controller =
      BrowserAnimationController::From(browser_view()->browser());
  const auto motion =
      controller->GetCurrentMotion(TabStripAnimations::kVerticalTabStrip);
  const int expand_amount =
      std::max(0, target_collapse_state_.uncollapsed_width -
                      tabs::kVerticalTabStripCollapsedWidth);
  const double expand_percent =
      *controller->GetCurrentValue(TabStripAnimations::kVerticalTabStrip,
                                   TabStripAnimations::kTabStripWidth);
  size.set_width(tabs::kVerticalTabStripCollapsedWidth +
                 (motion == TabStripAnimations::kExpand
                      ? std::floor<double>
                      : std::ceil<double>)(expand_amount * expand_percent));
  return size;
}`;

  const oldMinPrefTagged = (tag) => `gfx::Size VerticalTabStripRegionView::GetMinimumSize() const {
  if (zan::IsMemberBrowser(browser_view()->browser())) {  // ${tag}
    return gfx::Size(0, 0);
  }
  auto min_size = BaseTabStripRegionView::GetMinimumSize();
  min_size.set_width((state_controller_->IsCollapsed() || IsAnimatingSize())
                         ? tabs::kVerticalTabStripCollapsedWidth
                         : tabs::kVerticalTabStripUncollapsedMinWidth);
  return min_size;
}

gfx::Size VerticalTabStripRegionView::CalculatePreferredSize(
    const views::SizeBounds& available_size) const {
  if (zan::IsMemberBrowser(browser_view()->browser())) {
    return gfx::Size(0, 0);
  }
  auto size = BaseTabStripRegionView::CalculatePreferredSize(available_size);
  const auto* controller =
      BrowserAnimationController::From(browser_view()->browser());
  const auto motion =
      controller->GetCurrentMotion(TabStripAnimations::kVerticalTabStrip);
  const int expand_amount =
      std::max(0, target_collapse_state_.uncollapsed_width -
                      tabs::kVerticalTabStripCollapsedWidth);
  const double expand_percent =
      *controller->GetCurrentValue(TabStripAnimations::kVerticalTabStrip,
                                   TabStripAnimations::kTabStripWidth);
  size.set_width(tabs::kVerticalTabStripCollapsedWidth +
                 (motion == TabStripAnimations::kExpand
                      ? std::floor<double>
                      : std::ceil<double>)(expand_amount * expand_percent));
  return size;
}`;

  if (out.includes("ZAN_VTS_MEMBER_BROWSER_V7")) {
    // Already at V7.
  } else if (out.includes("ZAN_VTS_MEMBER_BROWSER_V6")) {
    out = replaceOnce(out, oldV6MinAndPref, v7MinAndPref, "vts:upgrade_v6_to_v7_sizes");
  } else if (out.includes("ZAN_VTS_MEMBER_BROWSER_V5")) {
    out = replaceOnce(out, oldV5MinAndPref, v7MinAndPref, "vts:upgrade_v5_to_v7_sizes");
  } else if (out.includes("ZAN_VTS_MEMBER_BROWSER_V4")) {
    out = replaceOnce(out, oldV4MinAndPref, v7MinAndPref, "vts:upgrade_v4_to_v7_sizes");
  } else if (out.includes("ZAN_VTS_MEMBER_BROWSER_V3")) {
    out = replaceOnce(out, oldMinPrefTagged("ZAN_VTS_MEMBER_BROWSER_V3"), v7MinAndPref, "vts:upgrade_v3_to_v7_sizes");
  } else if (out.includes("ZAN_VTS_MEMBER_BROWSER_V2")) {
    out = replaceOnce(out, oldMinPrefTagged("ZAN_VTS_MEMBER_BROWSER_V2"), v7MinAndPref, "vts:upgrade_v2_to_v7_sizes");
  } else if (out.includes("ZAN_VTS_MEMBER_BROWSER_V1")) {
    out = replaceOnce(out, oldMinPrefTagged("ZAN_VTS_MEMBER_BROWSER_V1"), v7MinAndPref, "vts:upgrade_v1_to_v7_sizes");
  } else {
    out = replaceOnce(out, oldMinPrefBase, v7MinAndPref, "vts:v7_zero_collapsed_sizes");
  }

  if (!out.includes("zan::ComputeSidebarShellLayout(")) {
    const positionShell = `void VerticalTabStripRegionView::LayoutZanSidebar(int allocated_width) {
  const bool is_member = zan::IsMemberBrowser(browser_view()->browser());
  if (is_member) {
    return;
  }

  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    const auto* anim_controller =
        BrowserAnimationController::From(browser_view()->browser());
    const bool flying_out =
        is_expanded_on_hover_ ||
        (anim_controller &&
         anim_controller->GetCurrentMotion(
             TabStripAnimations::kVerticalTabStrip) ==
             TabStripAnimations::kCollapseOnHover);
    // A pin can be reversed before the floating portion has finished shrinking.
    // Keep using its allocation until that portion is gone, in either direction.
    const bool docking_flyout =
        !flying_out && IsAnimatingSize() && anim_controller &&
        anim_controller
                ->GetCurrentValue(TabStripAnimations::kVerticalTabStrip,
                                  TabStripAnimations::kTabStripHoverWidth)
                .value_or(0.0) > 0.0;
    const bool floating_geometry = flying_out || docking_flyout;
    const int handle_width = floating_geometry ? kResizeAreaWidth : resize_area_width_;
    const int target_width = floating_geometry ? allocated_width : uncollapsed_width();
    const zan::SidebarShellLayout shell_layout = zan::ComputeSidebarShellLayout(
        bounds().width(), bounds().height(),
        flying_out ? 0 : zan_shell->reserved_top_caption_height(), handle_width,
        target_width, ${flyoutExtraPadding},
        is_member, flying_out, IsAnimatingSize(), docking_flyout, 0, 0,
        floating_geometry ? zan_shell->GetFlyoutWindowInset() : 0);
    if (!shell_layout.visible) {
      zan_shell->SetFlyoutLayoutActive(false, shadow_frame());
      zan_shell->SetVisible(false);
      zan_shell->SetBoundsRect(gfx::Rect());
      resize_area_->SetVisible(false);
      return;
    }
    const bool presentation_changed =
        !zan_shell->GetVisible() || zan_shell->flyout_layout_active() != flying_out;
    zan_shell->SetFlyoutLayoutActive(flying_out, shadow_frame());
    if (presentation_changed) {
      if (auto it = ZanVtsHelpers().find(this); it != ZanVtsHelpers().end()) {
        it->second->ApplyFrameColor();
      }
    }
    zan_shell->SetBoundsRect(gfx::Rect(shell_layout.x, shell_layout.y,
                                       shell_layout.w, shell_layout.h));
    zan_shell->SetVisible(true);
    if (is_expanded_on_hover_) {
      resize_area_->SetBoundsRect(gfx::Rect(shell_layout.x + shell_layout.w,
                                            shell_layout.y, kResizeAreaWidth,
                                            shell_layout.h));
      resize_area_->SetVisible(ShouldShowResizeArea());
    }
    if (flying_out || state_controller_->IsCollapsed()) {
      shadow_frame_->SetBoundsRect(zan_shell->bounds());
      zan_shell->UpdateFlyoutShadowClip(shadow_frame());
    }
  }
}

`;
    const minimumSize = "gfx::Size VerticalTabStripRegionView::GetMinimumSize() const {";
    out = replaceOnce(out, minimumSize, positionShell + minimumSize, "vts:position_shell_from_parent");
    const v5LayoutBlock = `  const bool member = zan::IsMemberBrowser(browser_view()->browser());
  if (member || GetViewByID(zan::kZanShellViewId)) {
    top_button_container_->SetVisible(false);
    content_area_view_->SetVisible(false);
    if (member) {
      resize_area_->SetVisible(false);
      return;
    }
  }

  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,`;

    const oldV4LayoutBlock = `  const bool is_member = zan::IsMemberBrowser(browser_view()->browser());
  if (is_member) {
    top_button_container_->SetVisible(false);
    content_area_view_->SetVisible(false);
    resize_area_->SetVisible(false);
    return;
  }

  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    top_button_container_->SetVisible(false);
    content_area_view_->SetVisible(false);
    if (!zan::ShouldShowSidebarShell(bounds().width(), is_member)) {
      zan_shell->SetVisible(false);
      zan_shell->SetBoundsRect(gfx::Rect());
      resize_area_->SetVisible(false);
      return;
    }
    const bool flying_out = is_expanded_on_hover_;
    const int top_y = zan_shell->reserved_top_caption_height();
    const int shell_w =
        flying_out ? bounds().width()
                   : std::max(0, bounds().width() - resize_area_width_);
    const int shell_h = std::max(0, bounds().height() - top_y);
    zan_shell->SetBoundsRect(gfx::Rect(0, top_y, shell_w, shell_h));
    zan_shell->SetVisible(true);
  }

  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,`;

    const oldV3LayoutBlock = `  if (zan::IsMemberBrowser(browser_view()->browser())) {
    top_button_container_->SetVisible(false);
    content_area_view_->SetVisible(false);
    resize_area_->SetVisible(false);
    return;
  }

  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    top_button_container_->SetVisible(false);
    content_area_view_->SetVisible(false);
    const int top_y = zan_shell->reserved_top_caption_height();
    const int shell_w = std::max(0, bounds().width() - resize_area_width_);
    const int shell_h = std::max(0, bounds().height() - top_y);
    zan_shell->SetBoundsRect(gfx::Rect(0, top_y, shell_w, shell_h));
    zan_shell->SetVisible(true);
  }

  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,`;

    const oldV1LayoutBlock = `  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    top_button_container_->SetVisible(false);
    content_area_view_->SetVisible(false);
    const int top_y = zan_shell->reserved_top_caption_height();
    const int shell_w = std::max(0, bounds().width() - resize_area_width_);
    const int shell_h = std::max(0, bounds().height() - top_y);
    zan_shell->SetBoundsRect(gfx::Rect(0, top_y, shell_w, shell_h));
    zan_shell->SetVisible(true);
  }

  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,`;

    if (out.includes(oldV4LayoutBlock)) {
      out = replaceOnce(out, oldV4LayoutBlock, v5LayoutBlock, "vts:upgrade_v4_to_v5_layout");
    } else if (out.includes(oldV3LayoutBlock)) {
      out = replaceOnce(out, oldV3LayoutBlock, v5LayoutBlock, "vts:upgrade_v3_to_v5_layout");
    } else if (out.includes(oldV1LayoutBlock)) {
      out = replaceOnce(out, oldV1LayoutBlock, v5LayoutBlock, "vts:upgrade_v1_to_v5_layout");
    } else {
      out = replaceOnce(
        out,
        "  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,",
        v5LayoutBlock,
        "vts:v5_layout_zan_shell"
      );
    }
  }

  out = replaceOnce(out,
    "  if (zan::IsShellEnabled()) {\n    if (!zan::IsMemberBrowser(browser_view->browser())) {",
    `  if (zan::IsShellEnabled()) {
    auto set_user_width = base::BindRepeating(
        [](VerticalTabStripRegionView* vts, int width) {
          vts->target_collapse_state_.uncollapsed_width = width;
          vts->state_controller_->SetUncollapsedWidth(width);
          vts->InvalidateLayout();
        },
        base::Unretained(this));
    if (!zan::IsMemberBrowser(browser_view->browser())) {`, "vts:absolute_width_callback");
  out = replaceOnce(out, "browser_view->browser(), state_controller_, this));",
    "browser_view->browser(), state_controller_, set_user_width));", "vts:absolute_width_shell");
  out = replaceOnce(out, "tabs::VerticalTabStripStateController* sc) {\n                auto* zan_shell",
    "tabs::VerticalTabStripStateController* sc, base::RepeatingCallback<void(int)> set_width) {\n                auto* zan_shell",
    "vts:absolute_width_promoter_parameter");
  out = replaceOnce(out, "std::make_unique<zan::ZanShellView>(browser, sc, vts));",
    "std::make_unique<zan::ZanShellView>(browser, sc, std::move(set_width)));",
    "vts:absolute_width_promoted_shell");
  out = replaceOnce(out, "base::Unretained(this), browser_view->browser(),\n              state_controller_));",
    "base::Unretained(this), browser_view->browser(),\n              state_controller_, std::move(set_user_width)));",
    "vts:absolute_width_promoter_binding");

  if (!out.includes("zan_shell->SetToolbarHeightInset(toolbar_height);")) {
    out = replaceOnce(
      out,
      "  top_button_container_->SetToolbarHeightForLayout(toolbar_height);",
      `  top_button_container_->SetToolbarHeightForLayout(toolbar_height);
  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    zan_shell->SetToolbarHeightInset(toolbar_height);
  }`,
      "vts:toolbar_height_inset"
    );
  }

  if (!out.includes("zan_shell->SetCaptionWidthInset(caption_button_width);")) {
    out = replaceOnce(
      out,
      "  top_button_container_->SetCaptionButtonWidthForLayout(caption_button_width);",
      `  top_button_container_->SetCaptionButtonWidthForLayout(caption_button_width);
  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    zan_shell->SetCaptionWidthInset(caption_button_width);
  }`,
      "vts:caption_width_inset"
    );
  }

  out = replaceOnce(
    out,
    "bool VerticalTabStripRegionView::ShouldShowResizeArea() const {",
    `bool VerticalTabStripRegionView::ShouldShowResizeArea() const {
  if (zan::IsShellEnabled() && !zan::ShouldShowSidebarShell(
          width(), zan::IsMemberBrowser(browser_view()->browser()))) {
    return false;
  }
  if (zan::IsShellEnabled() && is_expanded_on_hover_) {
    return organizer_panel_show_percent_ == 0.0;
  }`,
    "vts:flyout_resize_visibility"
  );
  // Floating bounds are set with the card after the parent assigns this frame's width.
  const stockHandle = "  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,";
  out = replaceOnce(out, stockHandle,
    "  if (!zan::IsShellEnabled() || !is_expanded_on_hover_)\n  " + stockHandle,
    "vts:flyout_handle_bounds");
  const resizeBegin = "  CHECK(tab_strip_view());\n  tab_strip_view()->SetIsAnimatingSize(!done_resizing);";
  out = replaceOnce(out, resizeBegin, `  auto* handle = static_cast<ZanSidebarResizeArea*>(resize_area_.get());
  if (const auto origin = handle->FloatingOrigin()) {
    if (!handle->HasResizeMovement(resize_amount))
      return;
    if (!done_resizing)
      state_controller_->SetIsResizing(true);
    if (!handle->finishing_capture_loss()) {
      int requested = std::clamp(*origin + resize_amount,
          tabs::kVerticalTabStripUncollapsedMinWidth, tabs::kVerticalTabStripUncollapsedMaxWidth);
      if (std::abs(requested - tabs::kVerticalTabStripDefaultUncollapsedWidth) < kSnapDistance)
        requested = tabs::kVerticalTabStripDefaultUncollapsedWidth;
      target_collapse_state_.uncollapsed_width = requested;
    }
    if (done_resizing) {
      state_controller_->SetUncollapsedWidth(uncollapsed_width());
      state_controller_->SetIsResizing(false);
    }
    InvalidateLayout();
    return;
  }
` + resizeBegin, "vts:hover_only_resize");
  out = replaceOnce(out,
    "  if (keep_current_state_lock_count_ > 0) {",
    `  if (keep_current_state_lock_count_ > 0 ||
      (zan::IsShellEnabled() && is_expanded_on_hover_ && resize_area_->is_resizing())) {`,
    "vts:keep_flyout_during_resize");

  if (!out.includes("if (auto* zan_shell = GetViewByID(zan::kZanShellViewId);\n        zan_shell && zan_shell->GetVisible())")) {
    if (out.includes("  shadow_frame_->SetBoundsRect(GetLocalBounds());")) {
      out = replaceOnce(
        out,
        "  shadow_frame_->SetBoundsRect(GetLocalBounds());",
        `  if (zan::IsShellEnabled() && state_controller_ &&
      ZanSidebarCanFloat(browser_view(), state_controller_)) {
    if (auto* zan_shell = GetViewByID(zan::kZanShellViewId);
        zan_shell && zan_shell->GetVisible()) {
      shadow_frame_->SetBoundsRect(zan_shell->bounds());
      static_cast<zan::ZanShellView*>(zan_shell)->UpdateFlyoutShadowClip(shadow_frame());
    } else {
      shadow_frame_->SetBoundsRect(GetLocalBounds());
    }
  } else {
    shadow_frame_->SetBoundsRect(GetLocalBounds());
  }`,
        "vts:v9_shadow_frame_hug_card"
      );
    }
  }

  // Prevent Windows WS_CHILD HWND transitions from prematurely collapsing flyout,
  // checking the laid-out floating card + Zen outside-leading-edge keep-alive.
  const handleMouseExitedLegacy = `void VerticalTabStripRegionView::HandleMouseExited() {
  if (zan::IsShellEnabled() && is_expanded_on_hover_ &&
      GetBoundsInScreen().Contains(
          display::Screen::Get()->GetCursorScreenPoint())) {
    return;
  }`;
  const handleMouseExitedPatched = `void VerticalTabStripRegionView::HandleMouseExited() {
  if (zan::IsShellEnabled() && is_expanded_on_hover_) {
    if (auto it = ZanVtsHelpers().find(this);
        it != ZanVtsHelpers().end() && it->second->IsCursorInKeepAliveZone()) {
      return;
    }
  }`;
  if (!out.includes(handleMouseExitedPatched)) {
    if (out.includes(handleMouseExitedLegacy)) {
      out = replaceOnce(
        out,
        handleMouseExitedLegacy,
        handleMouseExitedPatched,
        "vts:v8_handle_mouse_exited_upgrade"
      );
    } else {
      out = replaceOnce(
        out,
        "void VerticalTabStripRegionView::HandleMouseExited() {",
        handleMouseExitedPatched,
        "vts:v8_handle_mouse_exited_ws_child"
      );
    }
  }

  // Clear Zan hover/exit timers immediately on explicit collapse or dock so
  // pending flyout ticks never race with rapid Toggle Sidebar actions.
  if (!out.includes("it->second->ResetHoverTimers();")) {
    out = replaceOnce(
      out,
      `void VerticalTabStripRegionView::RequestCollapse(bool collapse) {
  target_collapse_state_.collapsed = collapse;
  if (collapse) {
    suppress_expand_on_hover_ = IsCollapseButtonHovered();
    ResetExpandOnHoverTimers();
  } else {
    suppress_expand_on_hover_ = false;
  }`,
      `void VerticalTabStripRegionView::RequestCollapse(bool collapse) {
  target_collapse_state_.collapsed = collapse;
  if (collapse) {
    suppress_expand_on_hover_ = IsCollapseButtonHovered();
    ResetExpandOnHoverTimers();
  } else {
    suppress_expand_on_hover_ = false;
  }
  if (auto it = ZanVtsHelpers().find(this); it != ZanVtsHelpers().end()) {
    it->second->ResetHoverTimers();
  }`,
      "vts:v5_request_collapse_reset_hover_timers"
    );
  }

  out = replaceOnce(out,
      "  if (!state_controller_->ShouldDisplayVerticalTabs() ||\n      !state_controller_->IsCollapsed()) {",
      "  if (!state_controller_->ShouldDisplayVerticalTabs() ||\n      !ZanSidebarCanFloat(browser_view(), state_controller_)) {",
      "vts:fullscreen_hover_state");

  out = replaceOnce(out, "VerticalTabStripRegionView::~VerticalTabStripRegionView() {",
      `void zan::SyncFullscreenSidebar(VerticalTabStripRegionView* region,
                                SidebarWindowMode mode) {
  if (auto it = ZanVtsHelpers().find(region); it != ZanVtsHelpers().end()) {
    it->second->SyncFullscreenMode(mode);
  }
}

VerticalTabStripRegionView::~VerticalTabStripRegionView() {`, "vts:sync_fullscreen_mode");

  out = replaceOnce(out, '#include "chrome/browser/ui/zan/zan_hooks.h"',
      '#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "chrome/browser/ui/zan/zan_fullscreen_sidebar.h"',
      "vts:fullscreen_sidebar_header");

  // Sync flyout exit watchdog with AnimateExpandOnHover(expand).
  if (!out.includes("it->second->StartFlyoutExitPoll();")) {
    out = replaceOnce(
      out,
      `void VerticalTabStripRegionView::AnimateExpandOnHover(bool expand) {
  is_expanded_on_hover_ = expand;
  ResetExpandOnHoverTimers();`,
      `void VerticalTabStripRegionView::AnimateExpandOnHover(bool expand) {
  is_expanded_on_hover_ = expand;
  ResetExpandOnHoverTimers();
  if (auto it = ZanVtsHelpers().find(this); it != ZanVtsHelpers().end()) {
    if (expand) {
      it->second->StartFlyoutExitPoll();
    } else {
      it->second->StopFlyoutExitPoll();
    }
  }`,
      "vts:v4_animate_expand_sync_poll"
    );
  }

  // The resize strip hands its events through a grip that draws the handle
  // beside a floating card and lights the frame gap's handle when docked.
  out = replaceOnce(out, '#include "chrome/browser/ui/zan/zan_shell_view.h"',
      '#include "chrome/browser/ui/zan/zan_shell_view.h"\n#include "chrome/browser/ui/zan/zan_sidebar_resize_grip.h"\n#include "ui/views/layout/fill_layout.h"',
      "vts:resize_grip_headers");
  out = replaceOnce(out, "  resize_area_ = AddChildView(std::make_unique<ZanSidebarResizeArea>(this));\n",
      `  resize_area_ = AddChildView(std::make_unique<ZanSidebarResizeArea>(this));
  if (zan::IsShellEnabled()) {
    resize_area_->SetLayoutManager(std::make_unique<views::FillLayout>());
    resize_area_->AddChildView(std::make_unique<zan::SidebarResizeGrip>(
        zan::SidebarResizeGrip::Role::kStrip,
        base::BindRepeating(
            [](BrowserView* view) -> std::optional<SkColor> {
              const auto argb = zan::GetFrameColorForBrowser(view->browser());
              return argb ? std::optional<SkColor>(static_cast<SkColor>(*argb))
                          : std::nullopt;
            },
            base::Unretained(browser_view))));
  }
`, "vts:resize_grip");

  return out;
});

patchFile("chrome/browser/ui/tabs/tab_strip_model.h", "ZAN_TAB_LIFECYCLE", (src) => {
  let out = replaceOnce(src, '#include "chrome/browser/ui/tabs/tab_model.h"',
    '#include "chrome/browser/ui/tabs/tab_model.h"\n#include "chrome/browser/ui/tabs/zan_tab_lifecycle.h"', "lifecycle:include");
  out = replaceOnce(out, "  Profile* profile() const { return profile_; }",
    "  zan::TabLifecycle& zan_lifecycle() { return zan_lifecycle_; }\n  Profile* profile() const { return profile_; }", "lifecycle:access");
  return replaceOnce(out, "  std::unique_ptr<tabs::TabStripCollection> contents_data_;",
    "  zan::TabLifecycle zan_lifecycle_;  // ZAN_TAB_LIFECYCLE\n  std::unique_ptr<tabs::TabStripCollection> contents_data_;", "lifecycle:storage");
});

patchFile("chrome/browser/ui/navigator/browser_navigator.cc", "ZAN_RELATED_TAB", (src) => {
  const capture = "  if (!params->source_contents && params->browser) {";
  let out = replaceOnce(src, capture, "  const bool zan_has_link_source = params->source_contents != nullptr;  // ZAN_RELATED_TAB\n" + capture,
    "lifecycle:capture_link_source");
  const open = "      // The navigation should insert a new tab into the target Browser.";
  return replaceOnce(out, open, `      if (zan_has_link_source && params->source_contents && params->tabstrip_index == -1 &&
          !(params->tabstrip_add_types & AddTabTypes::ADD_FORCE_INDEX) &&
          ui::PageTransitionCoreTypeIs(params->transition, ui::PAGE_TRANSITION_LINK) &&
          (params->disposition == ui::mojom::WindowOpenDisposition::kNewForegroundTab ||
           params->disposition == ui::mojom::WindowOpenDisposition::kNewBackgroundTab)) {
        auto* strip = params->browser->GetTabStripModel();
        auto* source = strip->zan_lifecycle().LinkSource(*strip, params->source_contents);
        const int index = strip->zan_lifecycle().OpenRelated(
            *strip, source, tab_to_insert.get(),
            params->disposition == ui::mojom::WindowOpenDisposition::kNewForegroundTab);
        if (index != TabStripModel::kNoTab) {
          params->tabstrip_index = index;
          params->tabstrip_add_types |= AddTabTypes::ADD_FORCE_INDEX;
          if (ui::PageTransitionTypeIncludingQualifiersIs(params->transition,
                                                         ui::PAGE_TRANSITION_LINK)) {
            params->tabstrip_add_types |= AddTabTypes::ADD_INHERIT_OPENER;
          }
          if (!group) {
            group = strip->GetTabGroupForTab(strip->GetIndexOfWebContents(source));
          }
        }
      }
` + open, "lifecycle:related");
});

patchFile("chrome/browser/ui/browser_commands.cc", "ZAN_OPEN_EMPTY_WINDOW_PLACEHOLDER_V1", (src) => {
  let out = src;
  if (!out.includes('#include "chrome/browser/ui/zan/zan_hooks.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/browser_commands.h"',
      '#include "chrome/browser/ui/browser_commands.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"',
      "browser_commands:zan_hooks_include"
    );
  }
  if (!out.includes("ZAN_BACK_WITHOUT_HISTORY")) {
    const query = "bool CanGoBack(content::WebContents* web_contents) {";
    out = replaceOnce(out, query, query + `
  if (auto available = zan::TabLifecycle::BackWithoutHistory(web_contents, false)) {
    return *available || (web_contents && web_contents->GetController().CanGoBack());
  }  // ZAN_BACK_WITHOUT_HISTORY`, "lifecycle:can_back");
    const button = "  // If no regular back navigation, check for back-to-opener.";
    out = replaceOnce(out, button, `  if (auto available = zan::TabLifecycle::BackWithoutHistory(web_contents, false)) {
    return *available;
  }
` + button, "lifecycle:back_button");
    const command = `void GoBack(BrowserWindowInterface* browser,
            ui::mojom::WindowOpenDisposition disposition) {`;
    out = replaceOnce(out, command, command + `
  auto* current = browser->GetTabStripModel()->GetActiveWebContents();
  if (current && disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&
      !current->GetController().CanGoBack() &&
      zan::TabLifecycle::BackWithoutHistory(current, false).has_value()) {
    return;
  }`, "lifecycle:modified_back");
    const back = "  // If no regular back navigation, try back-to-opener.";
    out = replaceOnce(out, back, `  if (zan::TabLifecycle::BackWithoutHistory(web_contents, true).has_value()) {
    return;
  }
` + back, "lifecycle:back");
  }
  out = replaceOnce(
    out,
    `  // Startup tabs could be created during browser creation. Add an empty tab
  // only if no tabs are created.
  if (browser->GetTabStripModel()->empty()) {
    AddTabAt(browser, GURL(), -1, true);
  }`,
    `  // Startup tabs could be created during browser creation. Add an empty tab
  // only if no tabs are created.
  // ZAN_OPEN_EMPTY_WINDOW_PLACEHOLDER_V1: seed fresh normal Zan windows with
  // the invisible empty placeholder instead of loading chrome://newtab/.
  if (browser->GetTabStripModel()->empty()) {
    if (zan::ShouldUseEmptyPlaceholderForEmptyBrowser(browser)) {
      std::unique_ptr<content::WebContents> wc = content::WebContents::Create(
          content::WebContents::CreateParams(profile));
      zan::MarkAsEmptyPlaceholderTab(wc.get());
      browser->GetTabStripModel()->AppendWebContents(std::move(wc),
                                                     /*foreground=*/true);
    } else {
      AddTabAt(browser, GURL(), -1, true);
    }
  }`,
    "browser_commands:open_empty_window_placeholder"
  );
  return out;
});

patchFile("chrome/browser/ui/BUILD.gn", "ZAN_UI_BUILD_GN_V2", (src) => {
  let out = src;
  if (!out.includes('source_set("browser_command_controller_impl") {\n    sources = [ "browser_command_controller.cc" ]\n    public_deps = [ ":browser_command_controller" ]\n    deps = [\n      "//chrome/browser/ui/zan:zan_hooks",')) {
    out = replaceOnce(
      out,
      '  source_set("browser_command_controller_impl") {\n    sources = [ "browser_command_controller.cc" ]\n    public_deps = [ ":browser_command_controller" ]\n    deps = [',
      '  source_set("browser_command_controller_impl") {\n    sources = [ "browser_command_controller.cc" ]\n    public_deps = [ ":browser_command_controller" ]\n    deps = [\n      "//chrome/browser/ui/zan:zan_hooks",',
      "ui_build_gn:command_controller_zan_hooks"
    );
  }
  if (!out.includes('"//chrome/browser/ui/zan:session_placement"')) {
    out = replaceOnce(
      out,
      'public = [ "browser_tabrestore.h" ]\n    public_deps = [',
      'public = [ "browser_tabrestore.h" ]\n    public_deps = [\n      "//chrome/browser/ui/zan:session_placement",',
      "ui_build_gn:browser_tabrestore_placement"
    );
  }
  out = replaceOnce(
    out,
    '  source_set("browser_commands_impl") {\n    sources = [ "browser_commands.cc" ]\n    public_deps = [ ":browser_commands" ]\n    deps = [',
    '  # ZAN_UI_BUILD_GN_V2\n  source_set("browser_commands_impl") {\n    sources = [ "browser_commands.cc" ]\n    public_deps = [ ":browser_commands" ]\n    deps = [\n      "//chrome/browser/ui/zan:zan_hooks",',
    "ui_build_gn:browser_commands_zan_hooks"
  );
  return out;
});

patchFile("chrome/browser/sessions/session_service_base.cc", "ZAN_REBUILD_SESSION_PLACEMENT", (src) => {
  let out = replaceOnce(src, '#include "chrome/browser/sessions/session_service_base.h"',
    '#include "chrome/browser/sessions/session_service_base.h"\n#include "chrome/browser/ui/zan/zan_session_placement.h"  // ZAN_REBUILD_SESSION_PLACEMENT',
    "session_service_base:placement_include");
  const tab = "      sessions::CreateSetTabWindowCommand(window_id, session_id));";
  out = replaceOnce(out, tab, tab + `
  if (auto data = zan::SerializedTabPlacement(tab); !data.empty()) {
    command_storage_manager()->AppendRebuildCommand(
        sessions::CreateAddTabExtraDataCommand(session_id, zan::kTabPlacement, data));
  }`, "session_service_base:tab_placement");
  const window = "  windows_to_track->insert(browser->GetSessionID());";
  return replaceOnce(out, window, `  if (auto space = zan::SerializedWindowSpace(browser); !space.empty()) {
    command_storage_manager()->AppendRebuildCommand(
        sessions::CreateAddWindowExtraDataCommand(
            browser->GetSessionID(), zan::kWindowSpace, space));
  }
` + window, "session_service_base:window_space");
});

patchFile("chrome/browser/sessions/session_restore.cc", "ZAN_SESSION_RESTORE_EMPTY_PLACEHOLDER_V1", (src) => {
  let out = src;
  if (!out.includes("ZAN_READ_SESSION_PLACEMENT")) {
    out = replaceOnce(out, '#include "chrome/browser/sessions/session_restore.h"',
      '#include "chrome/browser/sessions/session_restore.h"\n#include "chrome/browser/ui/zan/zan_session_placement.h"  // ZAN_READ_SESSION_PLACEMENT',
      "session_restore:placement_include");
    // Local placement IDs have no meaning on another device. Preserve every
    // unrelated extra-data entry when handling remote sessions.
    const foreignTab = "    WebContents* web_contents;\n    if (disposition ==";
    out = replaceOnce(out, foreignTab, `    auto foreign_extra = tab.extra_data;
    foreign_extra.erase(zan::kTabPlacement);
` + foreignTab, "session_restore:foreign_tab");
    for (const end of [");", ", std::nullopt);"]) {
      const anchor = "tab.user_agent_override, tab.extra_data,\n          true /* from_session_restore */" + end;
      out = replaceOnce(out, anchor, anchor.replace("tab.extra_data", "foreign_extra"),
                        "session_restore:foreign_data");
    }
    const group = "    // Apply the stored group.";
    out = replaceOnce(out, group, `    std::map<std::string, std::string> foreign_extra;
    if (is_foreign_session_restore_) {
      foreign_extra = tab.extra_data;
      foreign_extra.erase(zan::kTabPlacement);
    }
` + group, "session_restore:foreign_window_data");
    out = replaceOnce(out, "        tab.extra_data, true /* from_session_restore */, is_active_browser);",
      "        is_foreign_session_restore_ ? foreign_extra : tab.extra_data,\n        true /* from_session_restore */, is_active_browser);",
      "session_restore:local_tab_data");
  }
  if (!out.includes('#include "chrome/browser/ui/zan/zan_hooks.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/zan/zan_session_placement.h"  // ZAN_READ_SESSION_PLACEMENT',
      '#include "chrome/browser/ui/zan/zan_session_placement.h"  // ZAN_READ_SESSION_PLACEMENT\n#include "chrome/browser/ui/zan/zan_hooks.h"',
      "session_restore:zan_hooks_include"
    );
  }
  out = replaceOnce(
    out,
    `      if (startup_tabs_.empty() ||
          (startup_tabs_.size() == 1 && whats_new::IsEnabled() &&
           startup_tabs_[0].url == whats_new::GetWebUIStartupURL())) {
        // No tab browsers were created and no URLs were supplied on the command
        // line, or only the What's New page is specified at startup and may or
        // may not add a tab. Open the new tab page.
        startup_tabs_.emplace_back(chrome::ChromeUINewTabURLAsGURL());
      }
      AppendURLsToBrowser(browser, startup_tabs_);
      browser->GetWindow()->Show();`,
    `      // ZAN_SESSION_RESTORE_EMPTY_PLACEHOLDER_V1: suppress synthetic default
      // NTP on empty session restore (including What's New-only startup) and
      // seed the invisible empty-window placeholder before Show().
      if (startup_tabs_.empty() ||
          (startup_tabs_.size() == 1 && whats_new::IsEnabled() &&
           startup_tabs_[0].url == whats_new::GetWebUIStartupURL())) {
        // No tab browsers were created and no URLs were supplied on the command
        // line, or only the What's New page is specified at startup and may or
        // may not add a tab. Open the new tab page.
        if (!zan::ShouldSuppressSyntheticStartupNtp()) {
          startup_tabs_.emplace_back(chrome::ChromeUINewTabURLAsGURL());
        }
      }
      AppendURLsToBrowser(browser, startup_tabs_);
      if (!browser->GetTabStripModel()->count() &&
          zan::ShouldUseEmptyPlaceholderForEmptyBrowser(browser)) {
        std::unique_ptr<content::WebContents> wc = content::WebContents::Create(
            content::WebContents::CreateParams(profile_));
        zan::MarkAsEmptyPlaceholderTab(wc.get());
        browser->GetTabStripModel()->AppendWebContents(std::move(wc),
                                                       /*foreground=*/true);
      }
      browser->GetWindow()->Show();`,
    "session_restore:empty_placeholder_fallback"
  );
  out = replaceOnce(
    out,
    `           !browser_->GetProfile()->IsOffTheRecord() &&
           browser_->GetWindow()->IsVisible();`,
    `           !browser_->GetProfile()->IsOffTheRecord() &&
           // ZAN_RESTORE_INTO_HIDDEN_MEMBER: a Route D member hidden behind
           // another profile is alive, not about to be deleted.
           (browser_->GetWindow()->IsVisible() ||
            zan::IsHiddenLiveMemberBrowser(browser_));`,
    "session_restore:restore_into_hidden_member"
  );
  out = replaceOnce(
    out,
    `    if (browser_to_activate) {
      browser_to_activate->GetWindow()->Activate();
    }`,
    `    if (browser_to_activate && !zan_member_restore_ &&
        !zan::IsHiddenLiveMemberBrowser(browser_to_activate)) {
      browser_to_activate->GetWindow()->Activate();
    }`,
    "session_restore:keep_hidden_member_inactive"
  );
  // ZAN_MEMBER_SESSION_RESTORE: a Route D member's restore (started by
  // zan::BeginMemberRestore) only ever fills that member. Its profile's normal
  // windows merge into it, other windows are dropped, only the invisible
  // placeholder is replaced, and a member that is closing cancels the restore
  // as one that has closed does.
  out = replaceOnce(
    out,
    '#include "chrome/browser/ui/zan/zan_hooks.h"\n',
    '#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "chrome/browser/ui/zan/zan_member_restore.h"\n',
    "session_restore:member_restore_include"
  );
  out = replaceOnce(
    out,
    "  raw_ptr<BrowserWindowInterface, DanglingUntriaged> browser_;\n",
    "  raw_ptr<BrowserWindowInterface, DanglingUntriaged> browser_;\n\n" +
      "  // ZAN_MEMBER_SESSION_RESTORE\n  bool zan_member_restore_ = false;\n",
    "session_restore:member_restore_field"
  );
  // The one way a member restore ends without filling its member. It stops
  // observing first, so a browser closed from inside the notification cannot
  // re-enter, then tells whoever waits (ExitTypeService's crash ack) and ends.
  out = replaceOnce(
    out,
    "  Profile* profile() { return profile_; }\n",
    `  Profile* profile() { return profile_; }

  void CancelZanMemberRestore() {
    browser_collection_observation_.Reset();
    weak_factory_.InvalidateWeakPtrs();
    if (log_event_) {
      LogSessionServiceRestoreCanceledEvent(profile_);
    }
    SessionRestore::on_session_restored_callbacks()->Notify(profile_, 0);
    delete this;
  }
`,
    "session_restore:member_restore_cancel_exit"
  );
  out = replaceOnce(
    out,
    "    active_restorers.insert(this);\n",
    "    active_restorers.insert(this);\n" +
      "    zan_member_restore_ = zan::IsMemberRestorePending(browser_);\n",
    "session_restore:member_restore_flag"
  );
  out = replaceOnce(
    out,
    `  void OnBrowserClosed(BrowserWindowInterface* browser) override {
    if (browser == browser_) {
      if (log_event_) {
        LogSessionServiceRestoreCanceledEvent(profile_);
      }
      delete this;`,
    `  void OnBrowserClosed(BrowserWindowInterface* browser) override {
    if (browser == browser_) {
      // A member closed before its session was read.
      if (zan_member_restore_) {
        CancelZanMemberRestore();
        return;
      }
      if (log_event_) {
        LogSessionServiceRestoreCanceledEvent(profile_);
      }
      delete this;`,
    "session_restore:member_restore_closed_before_read"
  );
  out = replaceOnce(
    out,
    `      return;
    }

    ProcessSessionWindowsAndNotify(&windows_, active_window_id_);
  }`,
    `      return;
    }

    // Holds the crash lock for the rest of the restore.
    std::unique_ptr<zan::MemberRestore> zan_member =
        zan::TakeMemberRestore(browser_);
    if (zan_member_restore_ && (!ShouldRestoreToExistingBrowser() ||
                                !zan::IsLiveMemberBrowser(browser_))) {
      CancelZanMemberRestore();
      return;
    }
    if (zan_member_restore_) {
      // The last active normal window leads the merge: its selected tab is the
      // one selected and its Space the member's.
      std::ranges::stable_sort(
          windows_, {},
          [this](const std::unique_ptr<sessions::SessionWindow>& window) {
            if (window->type != sessions::SessionWindow::TYPE_NORMAL) {
              return 2;
            }
            return window->window_id == active_window_id_ ? 0 : 1;
          });
    }
    ProcessSessionWindowsAndNotify(&windows_, active_window_id_);
  }`,
    "session_restore:member_restore_cancel"
  );
  out = replaceOnce(
    out,
    `      if (is_first_window && is_normal_window &&
          ShouldRestoreToExistingBrowser()) {`,
    `      if (zan_member_restore_ &&
          (!is_normal_window || !ShouldRestoreToExistingBrowser() ||
           !zan::IsLiveMemberBrowser(browser_))) {
        continue;
      }
      if ((is_first_window || zan_member_restore_) && is_normal_window &&
          ShouldRestoreToExistingBrowser()) {`,
    "session_restore:member_restore_merge"
  );
  out = replaceOnce(
    out,
    `      bool close_active_tab = clobber_existing_tab_ && is_first_window &&
                              is_normal_window && active_tab &&
                              browser == browser_ && !window->tabs.empty();`,
    `      bool close_active_tab = clobber_existing_tab_ &&
                              (is_first_window || zan_member_restore_) &&
                              is_normal_window && active_tab &&
                              browser == browser_ && !window->tabs.empty() &&
                              (!zan_member_restore_ ||
                               zan::IsEmptyPlaceholderTab(active_tab));`,
    "session_restore:member_restore_clobber_placeholder"
  );
  if (out.includes("zan::RestoreWindowSpace(browser, window->extra_data);")) {
    return out;
  }
  const window = "      // 2. Track TYPE_NORMAL browsers.";
  return replaceOnce(out, window, `      if (is_normal_window && !is_foreign_session_restore_ &&
          (!zan_member_restore_ || is_first_window)) {
        zan::RestoreWindowSpace(browser, window->extra_data);
      }
` + window, "session_restore:window_space");
});

patchFile("chrome/browser/ui/browser_tabrestore.cc", "ZAN_BIND_RESTORED_TAB", (src) => {
  const out = replaceOnce(src, '#include "chrome/browser/ui/browser_tabrestore.h"',
    '#include "chrome/browser/ui/browser_tabrestore.h"\n#include "chrome/browser/ui/zan/zan_session_placement.h"  // ZAN_BIND_RESTORED_TAB',
    "browser_tabrestore:placement_include");
  const anchor = "  glic::RestoreGlicStateFromExtraData(web_contents.get(), extra_data);";
  return replaceOnce(out, anchor, `  if (from_session_restore && browser->GetProfile()->IsRegularProfile()) {
    zan::RestoreTabPlacement(web_contents.get(), extra_data);
  }
` + anchor, "browser_tabrestore:bind_before_insert");
});

patchFile("chrome/browser/ui/tabs/BUILD.gn", "ZAN_TAB_STRIP_IMPL_ZAN_HOOKS_V1", (src) => {
  let out = replaceOnce(
    src,
    '  source_set("tab_strip_impl") {\n    sources = [\n      "tab_close_types_data.cc",\n      "tab_strip_model.cc",\n      "tab_strip_model_delegate.cc",\n      "tab_strip_model_selection_state.cc",\n      "tab_strip_model_stats_recorder.cc",\n      "tab_strip_prefs.cc",\n      "tab_strip_scrubbing_metrics.cc",\n    ]\n\n    deps = [',
    '  source_set("tab_strip_impl") {\n    sources = [\n      "tab_close_types_data.cc",\n      "tab_strip_model.cc",\n      "tab_strip_model_delegate.cc",\n      "tab_strip_model_selection_state.cc",\n      "tab_strip_model_stats_recorder.cc",\n      "tab_strip_prefs.cc",\n      "tab_strip_scrubbing_metrics.cc",\n    ]\n\n    deps = [\n      # ZAN_TAB_STRIP_IMPL_ZAN_HOOKS_V1\n      "//chrome/browser/ui/zan:zan_hooks",',
    "tabs_build_gn:tab_strip_impl_zan_hooks"
  );
  out = replaceOnce(out, '      "tab_strip_model_stats_recorder.h",',
    '      "tab_strip_model_stats_recorder.h",\n      "zan_tab_lifecycle.h",', "lifecycle:header");
  out = replaceOnce(out, '      "tab_strip_model_stats_recorder.cc",',
    '      "tab_strip_model_stats_recorder.cc",\n      "zan_tab_lifecycle.cc",', "lifecycle:impl");
  return replaceOnce(out, "      # ZAN_TAB_STRIP_IMPL_ZAN_HOOKS_V1",
    '      "//chrome/browser/ui/performance_controls",\n      "//chrome/browser/ui/zan:session_placement",\n      # ZAN_TAB_STRIP_IMPL_ZAN_HOOKS_V1',
    "lifecycle:impl_deps");
});

patchFile("chrome/browser/ui/tabs/tab_strip_model.cc", "ZAN_KEEP_WINDOW_ON_LAST_TAB_CLOSE_V1", (src) => {
  let out = replaceOnce(
    src,
    '#include "chrome/browser/ui/tabs/tab_strip_model.h"',
    '#include "chrome/browser/ui/tabs/tab_strip_model.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "content/public/browser/web_contents.h"',
    "tab_strip_model:include_zan_hooks"
  );
  out = replaceOnce(
    out,
    `void TabStripModel::ExecuteCloseTabs(
    base::RepeatingCallback<std::vector<tabs::TabHandle>()> get_tabs_to_close,
    uint32_t close_types) {
  ReentrancyCheck reentrancy_check(&reentrancy_guard_);
  const std::vector<tabs::TabHandle> tab_handles_to_close =
      std::move(get_tabs_to_close).Run();

  std::vector<tabs::TabInterface*> tabs_to_close;
  std::vector<content::WebContents*> web_contents_to_close;
  for (tabs::TabHandle handle : tab_handles_to_close) {
    if (tabs::TabInterface* t = handle.Get()) {
      tabs_to_close.push_back(t);
      web_contents_to_close.push_back(t->GetContents());
    }
  }

  CreateHistoricalSplitIfClosing(tabs_to_close, close_types);
  CloseTabs(web_contents_to_close, close_types);
}`,
    `void TabStripModel::ExecuteCloseTabs(
    base::RepeatingCallback<std::vector<tabs::TabHandle>()> get_tabs_to_close,
    uint32_t close_types) {
  // ZAN_KEEP_WINDOW_ON_LAST_TAB_CLOSE_V1: Prepare invisible placeholder
  // OUTSIDE reentrancy_guard_ (same precedent as CloseAllTabsInGroup:1548-1563),
  // re-verify TabHandles after synchronous insertion observers run, then
  // acquire ReentrancyCheck for the close.
  ReentrancyCheck::ValidateNotReentrant(&reentrancy_guard_);
  const std::vector<tabs::TabHandle> tab_handles_to_close =
      std::move(get_tabs_to_close).Run();
  base::WeakPtr<TabStripModel> zan_ref = weak_factory_.GetWeakPtr();
  content::WebContents* zan_placeholder = nullptr;
  {
    int closable_count = 0;
    bool has_real = false;
    for (tabs::TabHandle handle : tab_handles_to_close) {
      if (tabs::TabInterface* t = handle.Get();
          t && GetIndexOfWebContents(t->GetContents()) != kNoTab &&
          IsTabClosable(t)) {
        ++closable_count;
        if (!zan::IsEmptyPlaceholderTab(t->GetContents())) {
          has_real = true;
        }
      }
    }
    if (zan::ShouldKeepEmptyWindowOnLastTabClose(
            delegate_->GetBrowserWindowInterface(), closing_all_,
            closable_count == count(), has_real)) {
      std::unique_ptr<content::WebContents> wc =
          content::WebContents::Create(
              content::WebContents::CreateParams(profile_));
      zan::MarkAsEmptyPlaceholderTab(wc.get());
      zan_placeholder = wc.get();
      AppendWebContents(std::move(wc), /*foreground=*/true);
      if (!zan_ref) {
        return;
      }
    }
  }
  {
    ReentrancyCheck reentrancy_check(&reentrancy_guard_);
    std::vector<tabs::TabInterface*> tabs_to_close;
    std::vector<content::WebContents*> web_contents_to_close;
    for (tabs::TabHandle handle : tab_handles_to_close) {
      if (tabs::TabInterface* t = handle.Get();
          t && t->GetContents() != zan_placeholder &&
          GetIndexOfWebContents(t->GetContents()) != kNoTab) {
        tabs_to_close.push_back(t);
        web_contents_to_close.push_back(t->GetContents());
      }
    }
    if (!web_contents_to_close.empty()) {
      CreateHistoricalSplitIfClosing(tabs_to_close, close_types);
      CloseTabs(web_contents_to_close, close_types);
    }
  }
  if (zan_ref && zan_placeholder) {
    int remaining_real = 0;
    for (int i = 0; i < count(); ++i) {
      if (!zan::IsEmptyPlaceholderTab(GetWebContentsAt(i))) {
        ++remaining_real;
      }
    }
    if (zan::ShouldCleanupPlaceholderAfterClose(true, remaining_real)) {
      const int ph_idx = GetIndexOfWebContents(zan_placeholder);
      if (ph_idx != kNoTab &&
          zan::IsEmptyPlaceholderTab(GetWebContentsAt(ph_idx))) {
        CloseWebContentsAt(ph_idx, TabCloseTypes::CLOSE_NONE);
      }
    }
  }
}`,
    "tab_strip_model:execute_close_tabs_placeholder"
  );
  out = replaceOnce(
    out,
    `  if (filtered_items.empty()) {
    return;
  }

  const bool closing_all = static_cast<int>(filtered_items.size()) == count();`,
    `  if (filtered_items.empty()) {
    return;
  }

  base::WeakPtr<TabStripModel> zan_ref = weak_factory_.GetWeakPtr();
  content::WebContents* zan_placeholder = nullptr;
  if (!reentrancy_guard_ && !closing_all_) {
    bool has_real = false;
    for (content::WebContents* c : filtered_items) {
      if (!zan::IsEmptyPlaceholderTab(c)) {
        has_real = true;
        break;
      }
    }
    if (zan::ShouldKeepEmptyWindowOnLastTabClose(
            delegate_->GetBrowserWindowInterface(), closing_all_,
            static_cast<int>(filtered_items.size()) == count(), has_real)) {
      std::vector<tabs::TabHandle> target_handles;
      target_handles.reserve(filtered_items.size());
      for (content::WebContents* c : filtered_items) {
        if (tabs::TabInterface* t = GetTabForWebContents(c)) {
          target_handles.push_back(t->GetHandle());
        }
      }
      std::unique_ptr<content::WebContents> wc =
          content::WebContents::Create(
              content::WebContents::CreateParams(profile_));
      zan::MarkAsEmptyPlaceholderTab(wc.get());
      zan_placeholder = wc.get();
      AppendWebContents(std::move(wc), /*foreground=*/true);
      if (!zan_ref) {
        return;
      }
      filtered_items.clear();
      for (tabs::TabHandle h : target_handles) {
        if (tabs::TabInterface* t = h.Get();
            t && t->GetContents() != zan_placeholder &&
            GetIndexOfWebContents(t->GetContents()) != kNoTab &&
            IsTabClosable(t)) {
          filtered_items.push_back(t->GetContents());
        }
      }
      if (filtered_items.empty()) {
        int remaining_real = 0;
        for (int i = 0; i < count(); ++i) {
          if (!zan::IsEmptyPlaceholderTab(GetWebContentsAt(i))) {
            ++remaining_real;
          }
        }
        if (zan::ShouldCleanupPlaceholderAfterClose(true, remaining_real)) {
          const int ph_idx = GetIndexOfWebContents(zan_placeholder);
          if (ph_idx != kNoTab &&
              zan::IsEmptyPlaceholderTab(GetWebContentsAt(ph_idx))) {
            CloseWebContentsAt(ph_idx, TabCloseTypes::CLOSE_NONE);
          }
        }
        return;
      }
    }
  }

  const bool closing_all = static_cast<int>(filtered_items.size()) == count();`,
    "tab_strip_model:close_tabs_placeholder_insert"
  );
  out = replaceOnce(
    out,
    `  if (closing_all) {
    // CloseAllTabsStopped is sent with reason kCloseAllCompleted if
    // closed_all; otherwise kCloseAllCanceled is sent.
    for (auto& observer : observers_) {
      observer.CloseAllTabsStopped(
          this, closed_all ? TabStripModelObserver::kCloseAllCompleted
                           : TabStripModelObserver::kCloseAllCanceled);
    }
  }`,
    `  if (closing_all) {
    // CloseAllTabsStopped is sent with reason kCloseAllCompleted if
    // closed_all; otherwise kCloseAllCanceled is sent.
    for (auto& observer : observers_) {
      observer.CloseAllTabsStopped(
          this, closed_all ? TabStripModelObserver::kCloseAllCompleted
                           : TabStripModelObserver::kCloseAllCanceled);
    }
  }

  if (zan_ref && zan_placeholder) {
    int remaining_real = 0;
    for (int i = 0; i < count(); ++i) {
      if (!zan::IsEmptyPlaceholderTab(GetWebContentsAt(i))) {
        ++remaining_real;
      }
    }
    if (zan::ShouldCleanupPlaceholderAfterClose(true, remaining_real)) {
      const int ph_idx = GetIndexOfWebContents(zan_placeholder);
      if (ph_idx != kNoTab &&
          zan::IsEmptyPlaceholderTab(GetWebContentsAt(ph_idx))) {
        CloseWebContentsAt(ph_idx, TabCloseTypes::CLOSE_NONE);
      }
    }
  }`,
    "tab_strip_model:close_tabs_placeholder_cleanup"
  );
  out = replaceOnce(out, "  OnActiveTabChanged(selection);",
    "  zan_lifecycle_.OnChange(change, selection);\n  OnActiveTabChanged(selection);", "lifecycle:selection");
  const batch = "  for (WebContents* contents : items) {\n    const int index = GetIndexOfWebContents(contents);";
  out = replaceOnce(out, batch,
    "  auto closing_batch = zan_lifecycle_.ClosingBatch(items);\n" + batch, "lifecycle:batch");
  const close = "  const bool removed_tab_is_split = tab_to_remove->IsSplit();";
  return replaceOnce(out, close, `  // ZAN_CLOSE_SELECTION: explicit selection and native split handling below take precedence.
  if (tab_detach_reason == tabs::TabInterface::DetachReason::kDelete &&
      !tab_to_remove->IsSplit() && selection_model_.size() == 1) {
    if (auto next = zan_lifecycle_.AfterClosing(*this, index)) {
      next_selected_index = *next;
    }
  }
` + close, "lifecycle:close");
});

patchFile("chrome/browser/ui/browser_command_controller.cc", "ZAN_SHORTCUT_INTERCEPT_V2", (src) => {
  let out = src;
  if (!out.includes('#include "chrome/browser/ui/zan/zan_hooks.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/browser_command_controller.h"',
      '#include "chrome/browser/ui/browser_command_controller.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"',
      "browser_command_controller:include"
    );
  }
  const legacyV1Block = `void BrowserCommandController::HandleCommandWithDisposition(
    int id,
    ui::mojom::WindowOpenDisposition disposition,
    base::TimeTicks time_stamp) {
  DCHECK(IsCommandEnabled(id)) << "Invalid/disabled command " << id;
  if (zan::TryHandleBrowserShortcut(browser_, id)) {
    return;
  }`;
  if (out.includes(legacyV1Block)) {
    out = replaceOnce(
      out,
      legacyV1Block,
      `void BrowserCommandController::HandleCommandWithDisposition(
    int id,
    ui::mojom::WindowOpenDisposition disposition,
    base::TimeTicks time_stamp) {
  DCHECK(IsCommandEnabled(id)) << "Invalid/disabled command " << id;`,
      "browser_command_controller:remove_legacy_v1_handle"
    );
  }
  out = replaceOnce(
    out,
    `  return command_updater_->ExecuteCommandWithDisposition(
      id, disposition, std::move(context), time_stamp);`,
    `  // ZAN_SHORTCUT_INTERCEPT_V2: Intercept BEFORE CommandActionUpdater
  // dispatches M159 BrowserActions (which bypass HandleCommandWithDisposition
  // for IDC_NEW_TAB, IDC_FOCUS_LOCATION, IDC_FOCUS_SEARCH, IDC_OPTIONS, etc.).
  if (zan::TryHandleBrowserShortcut(browser_, id)) {
    return true;
  }

  return command_updater_->ExecuteCommandWithDisposition(
      id, disposition, std::move(context), time_stamp);`,
    "browser_command_controller:execute_shortcut_v2"
  );
  return out;
});

patchFile("chrome/browser/ui/views/frame/browser_view.cc", "ZAN_HOST_TOOLBAR_OWNERSHIP", (src) => {
  let out = src;
  out = replaceOnce(out, "bool BrowserView::ShouldDrawTabStrip() const {",
      `bool zan::CanFloatSidebarInFullscreen(BrowserWindowInterface* browser) {
  if (!browser || !IsShellEnabled() || IsMemberBrowser(browser) ||
      browser->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
      IsRunningInAppMode() ||
      BrowserWindowFullscreenController::From(browser)->IsForceFullscreen()) {
    return false;
  }
  const auto* state = tabs::VerticalTabStripStateController::From(browser);
  auto* access = ExclusiveAccessManager::From(browser);
  if (!state || !state->ShouldDisplayVerticalTabs() || !access) {
    return false;
  }
  auto* fullscreen = access->fullscreen_controller();
  auto* contents = browser->GetTabStripModel()->GetActiveWebContents();
  return contents && !contents->IsFullscreen() &&
         fullscreen->IsFullscreenForBrowser() &&
         !fullscreen->IsWindowFullscreenForTabOrPending() &&
         !fullscreen->IsExtensionFullscreenOrPending();
}

bool BrowserView::ShouldDrawTabStrip() const {`,
      "browser_view:fullscreen_flyout_eligibility");
  out = replaceOnce(out,
      "  if (!WindowFeatureController::From(browser_)->SupportsWindowFeature(\n          WindowFeatureController::WindowFeature::kFeatureTabStrip)) {",
      `  if (browser_widget_ && IsFullscreen() && zan::IsShellEnabled() &&
      GetIsNormalType() && vertical_tab_strip_region_view_ &&
      vertical_tab_strip_region_view_->GetViewByID(zan::kZanShellViewId)) {
    return vertical_tab_strip_region_view_->GetTabStripView() &&
           zan::CanFloatSidebarInFullscreen(browser_);
  }
  if (!WindowFeatureController::From(browser_)->SupportsWindowFeature(
          WindowFeatureController::WindowFeature::kFeatureTabStrip)) {`,
      "browser_view:fullscreen_tab_strip");
  if (!out.includes("ZAN_WAVE5_PREHANDLE_KBD")) {
    if (!out.includes('#include "chrome/browser/ui/zan/zan_hooks.h"')) {
      out = replaceOnce(
        out,
        '#include "chrome/browser/ui/views/frame/browser_view.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"',
        "browser_view:include_zan_hooks"
      );
    }
    if (!out.includes('#include "chrome/browser/ui/zan/zan_switches.h"')) {
      out = replaceOnce(
        out,
        '#include "chrome/browser/ui/zan/zan_hooks.h"',
        '#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "chrome/browser/ui/zan/zan_switches.h"',
        "browser_view:include_zan_switches"
      );
    }

    // Offset FindBar below the Windows compact auto-reveal topbar so FindBar
    // never overlaps the revealed caption buttons (- [] X).
    out = replaceOnce(
      out,
      "  contents_bounds.Inset(gfx::Insets::TLBR(0, 0, 0, gfx::scrollbar_size()));\n  return multi_contents_view_->GetMirroredRect(contents_bounds);",
      `#if BUILDFLAG(IS_WIN)
  if (ShouldDrawVerticalTabStrip() &&
      zan::IsTopToolbarHiddenForBrowser(browser_) && !IsFullscreen()) {
    contents_bounds.Inset(gfx::Insets::TLBR(zan::kZanCompactTopbarHeight, 0, 0,
                                            gfx::scrollbar_size()));
    return multi_contents_view_->GetMirroredRect(contents_bounds);
  }
#endif
  contents_bounds.Inset(gfx::Insets::TLBR(0, 0, 0, gfx::scrollbar_size()));
  return multi_contents_view_->GetMirroredRect(contents_bounds);`,
      "browser_view:find_bar_compact_offset"
    );

    // Intercept Ctrl+K (Win/Linux) and Cmd+K (macOS) preemptively ONLY on
    // internal/blank pages (NTP, chrome://, about:blank) so web apps like
    // Google Docs, Gmail, Slack, GitHub, Notion, Linear, and VS Code Web keep
    // first-dibs on Ctrl/Cmd+K; when a web page does not preventDefault(),
    // Chromium's non-reserved IDC_FOCUS_SEARCH accelerator routes through
    // BrowserCommandController::HandleCommandWithDisposition to Zan's overlay.
    out = replaceOnce(
      out,
      "  content::KeyboardEventProcessingResult result =\n      browser_widget_->PreHandleKeyboardEvent(event);",
      `  // ZAN_WAVE5_PREHANDLE_KBD
  if (zan::IsShellEnabled() &&
      event.GetType() == blink::WebInputEvent::Type::kRawKeyDown &&
      !IsFullscreen()) {
    content::WebContents* active_wc = GetActiveWebContents();
    const GURL& active_url =
        active_wc ? active_wc->GetLastCommittedURL() : GURL::EmptyGURL();
    const bool is_internal_or_blank =
        !active_wc || active_url.is_empty() || active_url.SchemeIs("chrome") ||
        active_url.spec() == "about:blank";
    auto* eam = ExclusiveAccessManager::From(browser_);
    const bool keyboard_locked =
        eam && eam->keyboard_lock_controller()->IsKeyboardLockActive();
    const int modifiers = event.GetModifiers();
    constexpr int kZanShortcutMask = blink::WebInputEvent::kShiftKey |
                                     blink::WebInputEvent::kControlKey |
                                     blink::WebInputEvent::kAltKey |
                                     blink::WebInputEvent::kMetaKey;
#if BUILDFLAG(IS_MAC)
    constexpr int kZanExpectedModifier = blink::WebInputEvent::kMetaKey;
#else
    constexpr int kZanExpectedModifier = blink::WebInputEvent::kControlKey;
#endif
    if (is_internal_or_blank && !keyboard_locked &&
        (modifiers & blink::WebInputEvent::kIsAutoRepeat) == 0 &&
        event.windows_key_code == ui::VKEY_K &&
        (modifiers & kZanShortcutMask) == kZanExpectedModifier &&
        zan::TryHandleBrowserShortcut(browser_, IDC_FOCUS_SEARCH)) {
      return content::KeyboardEventProcessingResult::HANDLED;
    }
  }

  content::KeyboardEventProcessingResult result =
      browser_widget_->PreHandleKeyboardEvent(event);`,
      "browser_view:pre_handle_cmdk"
    );
  }

  const toolbarStart = "bool BrowserView::IsToolbarVisible() const {";
  const oldToolbarGuards = [
    "if (ShouldDrawVerticalTabStrip() && zan::IsTopToolbarHiddenForBrowser(browser_)) {",
    "if (zan::IsTopToolbarHiddenForBrowser(browser_)) {",
  ];
  const oldGuard = oldToolbarGuards.find((guard) => out.includes(toolbarStart + "\n  " + guard));
  out = replaceOnce(
    out,
    oldGuard ? toolbarStart + "\n  " + oldGuard + "\n    return false;\n  }" : toolbarStart,
    "bool BrowserView::IsToolbarVisible() const {\n  // ZAN_HOST_TOOLBAR_OWNERSHIP\n  if (zan::IsHostShowingMember(browser_) ||\n      (ShouldDrawVerticalTabStrip() && zan::IsTopToolbarHiddenForBrowser(browser_))) {\n    return false;\n  }",
    "browser_view:is_toolbar_visible"
  );

  // ZAN_WAVE9_MEMBER_LAYOUT_V4: Route D member browsers have no OS caption
  // buttons (macOS traffic lights / Windows caption controls), so clear frame
  // exclusions dynamically while IsMemberBrowser() is true; when promoted to a
  // standalone top-level window (UnregisterMemberBrowser), full frame exclusions
  // and native resize/maximize/fullscreen capabilities immediately resume while
  // preserving Chromium's live kFullscreenAllowed policy observer. Also syncs
  // flyout HWND trailing corner radii post-LayoutSuperclass (after
  // DoPostLayoutVisualAdjustments writes this frame's exact corners).
  if (!out.includes('#include "chrome/browser/ui/zan/zan_shell_view.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/zan/zan_switches.h"',
      '#include "chrome/browser/ui/zan/zan_compact_header_policy.h"\n#include "chrome/browser/ui/zan/zan_shell_view.h"\n#include "chrome/browser/ui/zan/zan_switches.h"\n#include "chrome/browser/ui/zan/zan_win_layout_policy.h"',
      "browser_view:include_zan_shell_and_policy"
    );
  } else if (!out.includes('#include "chrome/browser/ui/zan/zan_compact_header_policy.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/zan/zan_shell_view.h"',
      '#include "chrome/browser/ui/zan/zan_compact_header_policy.h"\n#include "chrome/browser/ui/zan/zan_shell_view.h"',
      "browser_view:include_zan_compact_header_policy"
    );
  }
  // Insert V6 Chromium header AFTER zan_win_layout_policy.h so cold and warm
  // trees produce byte-for-byte identical include order.
  if (!out.includes('#include "chrome/browser/ui/views/frame/custom_corners_background.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/zan/zan_win_layout_policy.h"',
      '#include "chrome/browser/ui/zan/zan_win_layout_policy.h"\n#include "chrome/browser/ui/views/frame/custom_corners_background.h"',
      "browser_view:include_custom_corners_background"
    );
  }
  const memberLayoutV6Block = `  // ZAN_WAVE9_MEMBER_LAYOUT_V7
  class ZanMemberBrowserViewLayoutDelegate final
      : public BrowserViewLayoutDelegateImpl {
   public:
    explicit ZanMemberBrowserViewLayoutDelegate(BrowserView& browser_view)
        : BrowserViewLayoutDelegateImpl(browser_view),
          browser_view_(browser_view) {}
    BrowserLayoutParams GetBrowserLayoutParams(
        bool use_browser_bounds) const override {
      BrowserLayoutParams params =
          BrowserViewLayoutDelegateImpl::GetBrowserLayoutParams(
              use_browser_bounds);
      if (zan::IsMemberBrowser(browser_view_->browser())) {
        params.leading_exclusion = {};
        params.trailing_exclusion = {};
      }
      return params;
    }
   private:
    const raw_ref<BrowserView> browser_view_;
  };
  std::unique_ptr<BrowserViewLayoutDelegate> zan_layout_delegate =
      zan::IsMemberBrowser(browser())
          ? std::unique_ptr<BrowserViewLayoutDelegate>(
                std::make_unique<ZanMemberBrowserViewLayoutDelegate>(*this))
          : std::make_unique<BrowserViewLayoutDelegateImpl>(*this);
  SetLayoutManager(BrowserViewLayout::CreateLayout(
      std::move(zan_layout_delegate), browser(), std::move(layout_views)));`;

  if (out.includes("// ZAN_WAVE9_MEMBER_LAYOUT_V6")) {
    out = replaceOnce(
      out,
      "// ZAN_WAVE9_MEMBER_LAYOUT_V6",
      "// ZAN_WAVE9_MEMBER_LAYOUT_V7",
      "browser_view:upgrade_member_layout_v6_to_v7"
    );
  } else if (out.includes("// ZAN_WAVE9_MEMBER_LAYOUT_V5")) {
    out = replaceOnce(
      out,
      "// ZAN_WAVE9_MEMBER_LAYOUT_V5",
      "// ZAN_WAVE9_MEMBER_LAYOUT_V7",
      "browser_view:upgrade_member_layout_v5_to_v7"
    );
  } else if (out.includes("// ZAN_WAVE9_MEMBER_LAYOUT_V4")) {
    out = replaceOnce(
      out,
      "// ZAN_WAVE9_MEMBER_LAYOUT_V4",
      "// ZAN_WAVE9_MEMBER_LAYOUT_V7",
      "browser_view:upgrade_member_layout_v4_to_v7"
    );
  } else if (out.includes("// ZAN_WAVE9_MEMBER_LAYOUT_V3")) {
    out = replaceOnce(
      out,
      "// ZAN_WAVE9_MEMBER_LAYOUT_V3",
      "// ZAN_WAVE9_MEMBER_LAYOUT_V7",
      "browser_view:upgrade_member_layout_v3_to_v7"
    );
  } else if (out.includes("// ZAN_WAVE9_MEMBER_LAYOUT_V2")) {
    out = replaceOnce(
      out,
      "// ZAN_WAVE9_MEMBER_LAYOUT_V2",
      "// ZAN_WAVE9_MEMBER_LAYOUT_V7",
      "browser_view:upgrade_member_layout_v2_to_v7"
    );
  } else if (out.includes("// ZAN_WAVE9_MEMBER_LAYOUT_V1")) {
    out = replaceOnce(
      out,
      `  // ZAN_WAVE9_MEMBER_LAYOUT_V1
  class ZanMemberBrowserViewLayoutDelegate final
      : public BrowserViewLayoutDelegateImpl {
   public:
    using BrowserViewLayoutDelegateImpl::BrowserViewLayoutDelegateImpl;
    BrowserLayoutParams GetBrowserLayoutParams(
        bool use_browser_bounds) const override {
      BrowserLayoutParams params =
          BrowserViewLayoutDelegateImpl::GetBrowserLayoutParams(
              use_browser_bounds);
      params.leading_exclusion = {};
      params.trailing_exclusion = {};
      return params;
    }
  };
  std::unique_ptr<BrowserViewLayoutDelegate> zan_layout_delegate =
      zan::IsMemberBrowser(browser())
          ? std::unique_ptr<BrowserViewLayoutDelegate>(
                std::make_unique<ZanMemberBrowserViewLayoutDelegate>(*this))
          : std::make_unique<BrowserViewLayoutDelegateImpl>(*this);
  SetLayoutManager(BrowserViewLayout::CreateLayout(
      std::move(zan_layout_delegate), browser(), std::move(layout_views)));`,
      memberLayoutV6Block,
      "browser_view:upgrade_member_layout_v1_to_v6"
    );
  } else {
    out = replaceOnce(
      out,
      `  SetLayoutManager(BrowserViewLayout::CreateLayout(
      std::make_unique<BrowserViewLayoutDelegateImpl>(*this), browser(),
      std::move(layout_views)));`,
      memberLayoutV6Block,
      "browser_view:member_layout_delegate"
    );
  }

  const v5PostLayoutBlock = `  LayoutSuperclass<views::View>(this);
  // Sync Zan flyout HWND trailing corner radii AFTER DoPostLayoutVisualAdjustments()
  // has written this frame's exact CustomCornersBackground corners (zero 1-frame lag).
  if (vertical_tab_strip_region_view_ && zan::IsShellEnabled() &&
      !zan::IsMemberBrowser(browser_.get())) {
    if (auto* zan_shell = static_cast<zan::ZanShellView*>(
            vertical_tab_strip_region_view_->GetViewByID(
                zan::kZanShellViewId))) {
      zan::TrailingCornerRadiiDip flyout_radii;
      if (zan_shell->flyout_layout_active() && zan_shell->GetVisible() &&
          vertical_tab_strip_region_view_->background()) {
        if (const auto radii = vertical_tab_strip_region_view_->background()
                                   ->GetRoundedCornerRadii()) {
          flyout_radii = zan::SelectTrailingCornerRadiiDip(
              radii->upper_left(), radii->upper_right(), radii->lower_right(),
              radii->lower_left(), base::i18n::IsRTL());
        }
      }
      zan_shell->SetFlyoutCornerRadii(flyout_radii.top, flyout_radii.bottom);
    }
  }`;

  const v6PostLayoutBlock = `  LayoutSuperclass<views::View>(this);
  // Suppress M159's default #D3E3FD frame-themed VTS backdrop & floating
  // corners while keeping CustomCornersBackground installed so
  // GetRoundedCornerRadii() stays valid for same-frame flyout corner sync.
  // Use layer opacity (never View::SetVisible(false)) on the floating corners
  // so BrowserViewTabbedLayoutImpl's visibility sync cannot trigger an
  // infinite LayoutManager::ViewVisibilitySet -> InvalidateLayout loop.
  if (vertical_tab_strip_region_view_ && zan::IsShellEnabled() &&
      !zan::IsMemberBrowser(browser_.get())) {
    if (vertical_tab_strip_top_corner_ &&
        vertical_tab_strip_top_corner_->layer()) {
      vertical_tab_strip_top_corner_->layer()->SetOpacity(0.0f);
    }
    if (vertical_tab_strip_bottom_corner_ &&
        vertical_tab_strip_bottom_corner_->layer()) {
      vertical_tab_strip_bottom_corner_->layer()->SetOpacity(0.0f);
    }
    if (auto* vts_bg = vertical_tab_strip_region_view_->background()) {
      if (auto* cc_bg = vts_bg->AsA<CustomCornersBackground>()) {
        cc_bg->SetVisible(false);
      }
    }
    if (auto* zan_shell = static_cast<zan::ZanShellView*>(
            vertical_tab_strip_region_view_->GetViewByID(
                zan::kZanShellViewId))) {
      zan::TrailingCornerRadiiDip flyout_radii;
      if (zan_shell->flyout_layout_active() && zan_shell->GetVisible() &&
          vertical_tab_strip_region_view_->background()) {
        if (const auto radii = vertical_tab_strip_region_view_->background()
                                   ->GetRoundedCornerRadii()) {
          flyout_radii = zan::SelectTrailingCornerRadiiDip(
              radii->upper_left(), radii->upper_right(), radii->lower_right(),
              radii->lower_left(), base::i18n::IsRTL());
        }
      }
      zan_shell->SetFlyoutCornerRadii(flyout_radii.top, flyout_radii.bottom,
                                      vertical_tab_strip_region_view_->shadow_frame());
    }
  }`;

  if (out.includes(v5PostLayoutBlock)) {
    out = replaceOnce(
      out,
      v5PostLayoutBlock,
      v6PostLayoutBlock,
      "browser_view:upgrade_v5_to_v6_post_layout"
    );
  } else if (!out.includes("cc_bg->SetVisible(false);")) {
    out = replaceOnce(
      out,
      "  LayoutSuperclass<views::View>(this);",
      v6PostLayoutBlock,
      "browser_view:post_layout_flyout_radii_sync"
    );
  }

  // Bind kFullscreenAllowed policy observer to WidgetDelegate::CanFullscreen()
  // (the non-member base capability) and gate CanResize/CanFullscreen/CanMaximize
  // dynamically on !zan::IsMemberBrowser(browser_). While attached as a member
  // (e.g. Win32 WS_CHILD), F11/IDC_FULLSCREEN is blocked; once promoted to
  // standalone, native capabilities and live policy updates work seamlessly.
  if (!out.includes("WidgetDelegate::CanFullscreen()));")) {
    out = replaceOnce(
      out,
      `  registrar_.Add(
      prefs::kFullscreenAllowed,
      base::BindRepeating(&BrowserView::UpdateFullscreenAllowedFromPolicy,
                          base::Unretained(this), CanFullscreen()));
  UpdateFullscreenAllowedFromPolicy(CanFullscreen());`,
      `  registrar_.Add(
      prefs::kFullscreenAllowed,
      base::BindRepeating(&BrowserView::UpdateFullscreenAllowedFromPolicy,
                          base::Unretained(this),
                          WidgetDelegate::CanFullscreen()));
  UpdateFullscreenAllowedFromPolicy(WidgetDelegate::CanFullscreen());`,
      "browser_view:fullscreen_policy_base_capability"
    );
  }
  if (!out.includes("!zan::IsMemberBrowser(browser_) && WidgetDelegate::CanResize()")) {
    out = replaceOnce(
      out,
      `bool BrowserView::CanResize() const {
  return WidgetDelegate::CanResize() &&
         GetWebApiWindowResizable().value_or(true);
}

bool BrowserView::CanFullscreen() const {
  return WidgetDelegate::CanFullscreen() &&
         GetWebApiWindowResizable().value_or(true);
}

bool BrowserView::CanMaximize() const {
  return WidgetDelegate::CanMaximize() &&
         GetWebApiWindowResizable().value_or(true);
}`,
      `bool BrowserView::CanResize() const {
  return !zan::IsMemberBrowser(browser_) && WidgetDelegate::CanResize() &&
         GetWebApiWindowResizable().value_or(true);
}

bool BrowserView::CanFullscreen() const {
  return !zan::IsMemberBrowser(browser_) && WidgetDelegate::CanFullscreen() &&
         GetWebApiWindowResizable().value_or(true);
}

bool BrowserView::CanMaximize() const {
  return !zan::IsMemberBrowser(browser_) && WidgetDelegate::CanMaximize() &&
         GetWebApiWindowResizable().value_or(true);
}`,
      "browser_view:member_dynamic_size_controls"
    );
  }

  if (!out.includes("zan::kZanCompactHeaderViewId")) {
    out = replaceOnce(
      out,
      `  if (organizer_tray_ && organizer_tray_->GetVisible()) {
    const gfx::Point point_in_tray_coords = views::View::ConvertPointToTarget(
        GetWidget()->GetRootView(), organizer_tray_, location);
    if (organizer_tray_->HitTestPoint(point_in_tray_coords) &&
        organizer_tray_->IsPositionInWindowCaption(point_in_tray_coords)) {
      return false;
    }
  }

  return true;`,
      `  if (organizer_tray_ && organizer_tray_->GetVisible()) {
    const gfx::Point point_in_tray_coords = views::View::ConvertPointToTarget(
        GetWidget()->GetRootView(), organizer_tray_, location);
    if (organizer_tray_->HitTestPoint(point_in_tray_coords) &&
        organizer_tray_->IsPositionInWindowCaption(point_in_tray_coords)) {
      return false;
    }
  }

#if BUILDFLAG(IS_WIN)
  // Keep events over the visible Windows Compact Header strip (both while
  // revealed for native HTCAPTION drag/dblclick and during slide-out) on the
  // top-level widget instead of descending into WebContents, leaving the
  // window's existing Aura WindowTargeter completely untouched.
  if (zan::IsShellEnabled() && GetWidget() && GetWidget()->GetRootView()) {
    if (auto* const frame_view = GetFrameView()) {
      if (views::View* compact_header =
              frame_view->GetViewByID(zan::kZanCompactHeaderViewId);
          compact_header && compact_header->GetVisible()) {
        const gfx::Point pt_in_header = views::View::ConvertPointToTarget(
            GetWidget()->GetRootView(), compact_header, location);
        if (compact_header->GetLocalBounds().Contains(pt_in_header)) {
          return false;
        }
      }
    }
  }
#endif

  return true;`,
      "browser_view:compact_header_event_descent"
    );
  }

  if (!out.includes("ZAN_WIN_TOGGLE_SIDEBAR_ACCEL_V3")) {
    out = replaceOnce(
      out,
      `    if (is_internal_or_blank && !keyboard_locked &&
        (modifiers & blink::WebInputEvent::kIsAutoRepeat) == 0 &&
        event.windows_key_code == ui::VKEY_K &&
        (modifiers & kZanShortcutMask) == kZanExpectedModifier &&
        zan::TryHandleBrowserShortcut(browser_, IDC_FOCUS_SEARCH)) {
      return content::KeyboardEventProcessingResult::HANDLED;
    }
  }`,
      `    if (is_internal_or_blank && !keyboard_locked &&
        (modifiers & blink::WebInputEvent::kIsAutoRepeat) == 0 &&
        event.windows_key_code == ui::VKEY_K &&
        (modifiers & kZanShortcutMask) == kZanExpectedModifier &&
        zan::TryHandleBrowserShortcut(browser_, IDC_FOCUS_SEARCH)) {
      return content::KeyboardEventProcessingResult::HANDLED;
    }
    // ZAN_WIN_TOGGLE_SIDEBAR_PREHANDLE_V2: Give Zan's global shortcuts
    // (Ctrl/Cmd+Shift+C quick copy URL; Win/Linux Ctrl+Shift+S toggle sidebar,
    // Ctrl+, Settings) browser priority on normal Zan windows. Route D target
    // enablement is enforced inside ZanShellView::HandleBrowserShortcut("copy_url")
    // on the resolved active Member/Host browser, and normal Zan windows always
    // consume Ctrl/Cmd+Shift+C so macOS never falls through to global Inspect.
    if (!keyboard_locked && !IsRunningInForcedAppMode() &&
        browser()->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL) {
      int zan_cmd = 0;
      if (event.windows_key_code == ui::VKEY_C &&
          (modifiers & kZanShortcutMask) ==
              (kZanExpectedModifier | blink::WebInputEvent::kShiftKey)) {
        zan_cmd = IDC_COPY_URL;
      }
#if !BUILDFLAG(IS_MAC)
      else if (event.windows_key_code == ui::VKEY_S &&
               (modifiers & kZanShortcutMask) ==
                   (blink::WebInputEvent::kControlKey |
                    blink::WebInputEvent::kShiftKey)) {
        zan_cmd = IDC_TOGGLE_VERTICAL_TABS;
      } else if (event.windows_key_code == ui::VKEY_OEM_COMMA &&
                 (modifiers & kZanShortcutMask) ==
                     blink::WebInputEvent::kControlKey) {
        zan_cmd = IDC_OPTIONS;
      }
#endif
      if (zan_cmd != 0) {
        if ((modifiers & blink::WebInputEvent::kIsAutoRepeat) != 0) {
          return content::KeyboardEventProcessingResult::HANDLED;
        }
        if (zan::TryHandleBrowserShortcut(browser_, zan_cmd)) {
          return content::KeyboardEventProcessingResult::HANDLED;
        }
      }
    }
  }`,
      "browser_view:win_prehandle_toggle_sidebar_and_settings"
    );
    out = replaceOnce(
      out,
      `    // Also register with the focus manager.
    focus_manager->RegisterAccelerator(
        accelerator, ui::AcceleratorManager::kNormalPriority, this);
  }`,
      `    // Also register with the focus manager.
    focus_manager->RegisterAccelerator(
        accelerator, ui::AcceleratorManager::kNormalPriority, this);
  }

  // ZAN_WIN_TOGGLE_SIDEBAR_ACCEL_V3: Register Zan's per-window accelerators on
  // every normal Zan BrowserView (host and Route D member), leaving
  // --disable-zan-shell, TYPE_POPUP, TYPE_DEVTOOLS, and app-mode untouched:
  // - Win/Linux: Ctrl+Shift+S -> IDC_TOGGLE_VERTICAL_TABS, Ctrl+, -> IDC_OPTIONS,
  //   Ctrl+Shift+C -> IDC_COPY_URL (DevTools stays on F12 / Ctrl+Shift+I).
  // - macOS: Cmd+Shift+C -> IDC_COPY_URL on the window's Views FocusManager
  //   (runs before ChromeCommandDispatcherDelegate's process-global hidden table;
  //   Cmd+Opt+C and non-Zan/popup/DevTools windows keep IDC_DEV_TOOLS_INSPECT).
  if (zan::IsShellEnabled() && !is_app_mode &&
      browser()->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL) {
    auto register_zan_accel = [&](const ui::Accelerator& accel, int cmd_id,
                                  bool override_existing) {
      auto it = accelerator_table_.find(accel);
      if (it == accelerator_table_.end()) {
        accelerator_table_[accel] = cmd_id;
        focus_manager->RegisterAccelerator(
            accel, ui::AcceleratorManager::kNormalPriority, this);
      } else if (override_existing && it->second != cmd_id) {
        focus_manager->UnregisterAccelerator(accel, this);
        it->second = cmd_id;
        focus_manager->RegisterAccelerator(
            accel, ui::AcceleratorManager::kNormalPriority, this);
      }
    };
#if BUILDFLAG(IS_MAC)
    register_zan_accel(
        ui::Accelerator(ui::VKEY_C, ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN),
        IDC_COPY_URL, true);
#else
    register_zan_accel(
        ui::Accelerator(ui::VKEY_S, ui::EF_CONTROL_DOWN | ui::EF_SHIFT_DOWN),
        IDC_TOGGLE_VERTICAL_TABS, false);
    register_zan_accel(ui::Accelerator(ui::VKEY_OEM_COMMA, ui::EF_CONTROL_DOWN),
                       IDC_OPTIONS, false);
    register_zan_accel(
        ui::Accelerator(ui::VKEY_C, ui::EF_CONTROL_DOWN | ui::EF_SHIFT_DOWN),
        IDC_COPY_URL, true);
#endif
  }`,
      "browser_view:win_toggle_sidebar_accel"
    );
    out = replaceOnce(
      out,
      `  int command_id;
  // Though AcceleratorManager should not send unknown |accelerator| to us, it's
  // still possible the command cannot be executed now.
  if (!FindCommandIdForAccelerator(accelerator, &command_id)) {
    return false;
  }`,
      `  // Handle Zan's per-window IDC_COPY_URL and swallow non-repeatable repeats
  // BEFORE FindCommandIdForAccelerator rejects them (which would otherwise let
  // macOS fall through to global_keyboard_shortcuts_mac.mm Inspect, or check
  // Host's command_updater instead of the active Route D Member's profile).
  if (zan::IsShellEnabled() && !IsRunningInForcedAppMode() &&
      browser()->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL) {
    if (auto it = accelerator_table_.find(accelerator);
        it != accelerator_table_.end()) {
      if (it->second == IDC_COPY_URL) {
        if (accelerator.IsRepeat()) {
          return true;
        }
        if (zan::TryHandleBrowserShortcut(browser_, IDC_COPY_URL)) {
          return true;
        }
      }
#if !BUILDFLAG(IS_MAC)
      if (accelerator.IsRepeat() &&
          (it->second == IDC_TOGGLE_VERTICAL_TABS ||
           it->second == IDC_OPTIONS)) {
        return true;
      }
#endif
    }
  }

  int command_id;
  // Though AcceleratorManager should not send unknown |accelerator| to us, it's
  // still possible the command cannot be executed now.
  if (!FindCommandIdForAccelerator(accelerator, &command_id)) {
    return false;
  }`,
      "browser_view:win_toggle_sidebar_no_repeat"
    );
  }

  out = replaceOnce(out, '#include "chrome/browser/ui/zan/zan_hooks.h"',
      '#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "chrome/browser/ui/zan/zan_fullscreen_sidebar.h"',
      "browser_view:fullscreen_sidebar_header");
  return out;
});

patchFile(
  "chrome/browser/global_keyboard_shortcuts_mac.mm",
  "ZAN_MAC_CMD_K_SHORTCUT",
  (src) =>
    replaceOnce(
      src,
      "      {true,  false, false, true,  kVK_ANSI_R,            IDC_SHOW_READING_MODE_KEYBOARD},\n    });",
      "      {true,  false, false, true,  kVK_ANSI_R,            IDC_SHOW_READING_MODE_KEYBOARD},\n      // ZAN_MAC_CMD_K_SHORTCUT\n      {true,  false, false, false, kVK_ANSI_K,            IDC_FOCUS_SEARCH},\n    });",
      "global_keyboard_shortcuts_mac:cmd_k"
    )
);

patchFile(
  "chrome/browser/ui/views/frame/browser_caption_button_container_win.h",
  "SetZanCompactMode",
  (src) => {
    let out = replaceOnce(
      src,
      '#include "base/memory/raw_ptr.h"',
      '#include "base/memory/raw_ptr.h"\n#include "third_party/skia/include/core/SkColor.h"',
      "caption_container_win_h:skcolor"
    );
    out = replaceOnce(
      out,
      "  void OnWindowControlsOverlayEnabledChanged();",
      "  void OnWindowControlsOverlayEnabledChanged();\n  void SetZanCompactMode(bool enabled);\n  void SetZanOverlayBackground(SkColor color);",
      "caption_container_win_h:setter"
    );
    out = replaceOnce(
      out,
      "  const raw_ptr<BrowserFrameViewWin> frame_view_;",
      "  bool zan_compact_mode_ = false;\n  SkColor zan_compact_bg_color_ = SK_ColorTRANSPARENT;\n  const raw_ptr<BrowserFrameViewWin> frame_view_;",
      "caption_container_win_h:member"
    );
    return out;
  }
);

patchFile(
  "chrome/browser/ui/views/frame/browser_caption_button_container_win.cc",
  "SetZanCompactMode",
  (src) => {
    let out = replaceOnce(
      src,
      `void BrowserCaptionButtonContainer::OnWindowControlsOverlayEnabledChanged() {
  if (frame_view_->GetBrowserView()->IsWindowControlsOverlayEnabled()) {
    SetBackground(
        views::CreateSolidBackground(frame_view_->GetTitlebarColor()));

    // BrowserView paints to a layer, so this view must do the same to ensure
    // that it paints on top of the BrowserView.
    SetPaintToLayer();
  } else {
    SetBackground(nullptr);
    DestroyLayer();
  }
  UpdateButtonToolTipsForWindowControlsOverlay();
}

void BrowserCaptionButtonContainer::OnThemeChanged() {
  if (frame_view_->GetBrowserView()->IsWindowControlsOverlayEnabled()) {
    SetBackground(
        views::CreateSolidBackground(frame_view_->GetTitlebarColor()));
  }
  views::View::OnThemeChanged();
}`,
      `void BrowserCaptionButtonContainer::OnWindowControlsOverlayEnabledChanged() {
  const bool needs_overlay_layer =
      frame_view_->GetBrowserView()->IsWindowControlsOverlayEnabled() ||
      zan_compact_mode_;
  if (needs_overlay_layer) {
    const SkColor bg = frame_view_->GetTitlebarColor();
    zan_compact_bg_color_ = bg;

    // BrowserView paints to a layer, so this view must do the same to ensure
    // that it paints on top of the BrowserView.
    if (!layer()) {
      SetPaintToLayer();
    }
    SetZanOverlayBackground(bg);
  } else {
    zan_compact_bg_color_ = SK_ColorTRANSPARENT;
    SetBackground(nullptr);
    DestroyLayer();
  }
  UpdateButtonToolTipsForWindowControlsOverlay();
}

void BrowserCaptionButtonContainer::SetZanCompactMode(bool enabled) {
  if (zan_compact_mode_ == enabled) {
    if (zan_compact_mode_) {
      const SkColor bg = frame_view_->GetTitlebarColor();
      if (bg != zan_compact_bg_color_) {
        zan_compact_bg_color_ = bg;
        SetZanOverlayBackground(bg);
        if (layer()) {
          SchedulePaint();
        }
      }
    }
    return;
  }
  zan_compact_mode_ = enabled;
  OnWindowControlsOverlayEnabledChanged();
}

// In Zan compact mode the buttons sit on the compact header bar, which is
// already the titlebar colour. A fill of their own would hide the web card's
// shadow that the bar carries along its bottom edge. Without the fill the
// layer must not claim to be opaque either (a new layer does by default), or
// the compositor drops the bar and its shadow behind the buttons.
void BrowserCaptionButtonContainer::SetZanOverlayBackground(SkColor color) {
  const bool fills =
      frame_view_->GetBrowserView()->IsWindowControlsOverlayEnabled();
  if (fills) {
    SetBackground(views::CreateSolidBackground(color));
  } else {
    SetBackground(nullptr);
  }
  if (layer()) {
    layer()->SetFillsBoundsOpaquely(fills);
  }
}

void BrowserCaptionButtonContainer::OnThemeChanged() {
  if (frame_view_->GetBrowserView()->IsWindowControlsOverlayEnabled() ||
      zan_compact_mode_) {
    const SkColor bg = frame_view_->GetTitlebarColor();
    zan_compact_bg_color_ = bg;
    SetZanOverlayBackground(bg);
  }
  views::View::OnThemeChanged();
}`,
      "caption_container_win_cc:compact_layer"
    );

    out = replaceOnce(
      out,
      `  if (frame_view_->GetBrowserView()->IsWindowControlsOverlayEnabled()) {
    SetBackground(
        views::CreateSolidBackground(frame_view_->GetTitlebarColor()));
    // BrowserView paints to a layer, so this must do the same to ensure that it
    // paints on top of the BrowserView.
    SetPaintToLayer();
  }`,
      `  if (frame_view_->GetBrowserView()->IsWindowControlsOverlayEnabled() ||
      zan_compact_mode_) {
    // BrowserView paints to a layer, so this must do the same to ensure that it
    // paints on top of the BrowserView.
    if (!layer()) {
      SetPaintToLayer();
    }
    SetZanOverlayBackground(frame_view_->GetTitlebarColor());
  }`,
      "caption_container_win_cc:added_to_widget"
    );

    out = replaceOnce(
      out,
      '#include "ui/base/metadata/metadata_impl_macros.h"',
      '#include "ui/base/metadata/metadata_impl_macros.h"\n#include "ui/compositor/layer.h"',
      "caption_container_win_cc:layer_include"
    );

    return out;
  }
);

patchFile(
  "chrome/browser/ui/views/frame/browser_frame_view_win.h",
  "ZAN_COMPACT_TOPBAR_WIN_H_V3",
  (src) => {
    const v3Members = `  // ZAN_COMPACT_TOPBAR_WIN_H_V3
  class ZanCompactTopbarView;
  class ZanCompactHoverMonitor;

  bool IsZanCompactTopbarMode() const;
  gfx::Rect GetZanCompactTopbarBounds() const;
  void SetZanCompactTopbarRevealed(bool revealed);
  void HideCompactTopbarAfterAnimation();
  void UpdateZanCompactTopbarAppearance();

  raw_ptr<ZanCompactTopbarView> zan_compact_topbar_ = nullptr;
  std::unique_ptr<ZanCompactHoverMonitor> zan_compact_hover_monitor_;
  base::OneShotTimer zan_compact_hide_anim_timer_;
  bool zan_compact_revealed_ = false;

  // The container holding the caption buttons (minimize, maximize, close, etc.)
  raw_ptr<BrowserCaptionButtonContainer> caption_button_container_;`;

    const v2Members = v3Members.replace("ZAN_COMPACT_TOPBAR_WIN_H_V3", "ZAN_COMPACT_TOPBAR_WIN_H_V2");

    const v1Members = `  class ZanCompactTopbarView;
  class ZanCompactHoverMonitor;

  bool IsZanCompactTopbarMode() const;
  gfx::Rect GetZanCompactTopbarBounds() const;
  void SetZanCompactTopbarRevealed(bool revealed);
  void UpdateZanCompactTopbarAppearance();

  raw_ptr<ZanCompactTopbarView> zan_compact_topbar_ = nullptr;
  std::unique_ptr<ZanCompactHoverMonitor> zan_compact_hover_monitor_;
  bool zan_compact_revealed_ = false;

  // The container holding the caption buttons (minimize, maximize, close, etc.)
  raw_ptr<BrowserCaptionButtonContainer> caption_button_container_;`;

    let out = src;
    if (!out.includes('#include "base/timer/timer.h"')) {
      if (out.includes("#include <array>\n#include <memory>")) {
        out = replaceOnce(
          out,
          "#include <array>\n#include <memory>",
          '#include <array>\n#include <memory>\n#include "base/timer/timer.h"',
          "frame_view_win_h:upgrade_v1_timer"
        );
      } else {
        out = replaceOnce(
          out,
          "#include <array>",
          '#include <array>\n#include <memory>\n#include "base/timer/timer.h"',
          "frame_view_win_h:memory_timer"
        );
      }
    }
    if (!out.includes("SkColor GetFrameColor(BrowserFrameActiveState active_state) const override;")) {
      out = replaceOnce(
        out,
        "  SkColor GetTitlebarColor() const;",
        "  SkColor GetFrameColor(BrowserFrameActiveState active_state) const override;\n  SkColor GetTitlebarColor() const;",
        "frame_view_win_h:get_frame_color_override"
      );
    }
    if (!out.includes("void AddedToWidget() override;")) {
      out = replaceOnce(
        out,
        "  // views::View:\n  void OnPaint(gfx::Canvas* canvas) override;\n  void Layout(PassKey) override;",
        "  // views::View:\n  void AddedToWidget() override;\n  void RemovedFromWidget() override;\n  void OnPaint(gfx::Canvas* canvas) override;\n  void Layout(PassKey) override;",
        "frame_view_win_h:widget_lifecycle"
      );
    }
    if (out.includes(v2Members)) {
      out = replaceOnce(out, v2Members, v3Members, "frame_view_win_h:upgrade_v2_to_v3_members");
    } else if (out.includes(v1Members)) {
      out = replaceOnce(out, v1Members, v3Members, "frame_view_win_h:upgrade_v1_to_v3_members");
    } else {
      out = replaceOnce(
        out,
        "  // The container holding the caption buttons (minimize, maximize, close, etc.)\n  raw_ptr<BrowserCaptionButtonContainer> caption_button_container_;",
        v3Members,
        "frame_view_win_h:compact_members"
      );
    }
    return out;
  }
);

patchFile(
  "chrome/browser/ui/views/frame/browser_frame_view_win.cc",
  "ZAN_COMPACT_TOPBAR_WIN_V9",
  (src) => {
    let out = src;

    const v9ClassesBlock = `// ZAN_COMPACT_TOPBAR_WIN_V9
// Floating auto-reveal compact titlebar strip shown on top-edge hover,
// touch-edge gesture, or Alt+Shift+Y keyboard toggle when Zan hides the
// permanent top toolbar on Windows. Styled borderless and title-free to match
// the Space frame seamlessly with solid slide layer animation (0px page
// reflow, zero translucent mid-frame bleed), a screen-cursor exit watchdog,
// Space-matched GetFrameColor(), and native HTCAPTION drag/dblclick routing.
// Under its bottom edge the web card keeps its rounded top corners.
namespace {

// The corner tiles under the bar start on a whole pixel at 125/150/175%, and
// so does the bar at the far end of its slide.
static_assert(zan::kZanCompactTopbarHeight % zan::kZanInsetPieceGrid == 0);
static_assert(zan::kZanBarCutoutDrop % zan::kZanInsetPieceGrid == 0);

zan::CompactHeaderRect ToCompactRect(const gfx::Rect& r) {
  return zan::CompactHeaderRect{r.x(), r.y(), r.width(), r.height()};
}

void AnimateCompactLayer(ui::Layer* layer,
                         bool reveal,
                         int bar_height,
                         bool snap_start) {
  if (!layer) {
    return;
  }
  // The card's corner tiles hang kZanBarCutoutDrop under the bar: the slide
  // carries them off the window too, so hiding the bar when it ends changes
  // no pixel. The bar and the caption buttons both sit at WindowTopY().
  const int travel = zan::BarSlideTravel(bar_height, layer->bounds().y());
  const float hidden_y = zan::ComputeCompactSlideOffsetY(false, travel);
  if (reveal && snap_start) {
    layer->SetTransform(gfx::Transform::MakeTranslation(0.0f, hidden_y));
  }
  layer->SetOpacity(1.0f);
  ui::ScopedLayerAnimationSettings settings(layer->GetAnimator());
  settings.SetPreemptionStrategy(
      ui::LayerAnimator::IMMEDIATELY_ANIMATE_TO_NEW_TARGET);
  settings.SetTransitionDuration(base::Milliseconds(
      reveal ? zan::kZanCompactRevealAnimMs : zan::kZanCompactHideAnimMs));
  settings.SetTweenType(gfx::Tween::FAST_OUT_SLOW_IN);
  layer->SetTransform(gfx::Transform::MakeTranslation(
      0.0f, zan::ComputeCompactSlideOffsetY(reveal, travel)));
}

void ResetCompactLayerState(ui::Layer* layer) {
  if (!layer) {
    return;
  }
  layer->GetAnimator()->StopAnimating();
  layer->SetTransform(gfx::Transform());
  layer->SetOpacity(1.0f);
}

}  // namespace

class BrowserFrameViewWin::ZanCompactTopbarView : public views::View {
  METADATA_HEADER(ZanCompactTopbarView, views::View)

 public:
  ZanCompactTopbarView() {
    SetID(zan::kZanCompactHeaderViewId);
    SetPaintToLayer();
    layer()->SetFillsBoundsOpaquely(false);
    SetCanProcessEventsWithinSubtree(false);
    SetVisible(false);
    card_cutout_.AttachToBar(this);
  }
  ZanCompactTopbarView(const ZanCompactTopbarView&) = delete;
  ZanCompactTopbarView& operator=(const ZanCompactTopbarView&) = delete;
  ~ZanCompactTopbarView() override = default;

  void UpdateAppearance(SkColor bg_color) {
    card_cutout_.Sync(bg_color);
    if (!appearance_initialized_ || bg_color != last_bg_color_) {
      last_bg_color_ = bg_color;
      SetBackground(views::CreateSolidBackground(bg_color));
      if (layer()) {
        layer()->SetFillsBoundsOpaquely(SkColorGetA(bg_color) == SK_AlphaOPAQUE);
      }
      appearance_initialized_ = true;
      SchedulePaint();
    }
  }

 private:
  bool appearance_initialized_ = false;
  SkColor last_bg_color_ = SK_ColorTRANSPARENT;
  zan::ZanBarCardCutout card_cutout_;
};

BEGIN_METADATA(BrowserFrameViewWin, ZanCompactTopbarView)
END_METADATA

class BrowserFrameViewWin::ZanCompactHoverMonitor : public ui::EventObserver {
 public:
  explicit ZanCompactHoverMonitor(BrowserFrameViewWin* frame_view)
      : frame_view_(frame_view) {}
  ZanCompactHoverMonitor(const ZanCompactHoverMonitor&) = delete;
  ZanCompactHoverMonitor& operator=(const ZanCompactHoverMonitor&) = delete;
  ~ZanCompactHoverMonitor() override { Stop(); }

  void Start(gfx::NativeWindow native_window) {
    Stop();
    if (!native_window) {
      return;
    }
    // Subscribe to mouse moves/presses, touch edge presses/moves, and keyboard
    // Alt+Shift+Y / Esc triggers (kMouseDragged is omitted so text-selection
    // drags to the top edge never pop the bar; upward/out-of-window cursor
    // exits are caught by the 100ms screen-cursor polling watchdog).
    monitor_ = views::EventMonitor::CreateWindowMonitor(
        this, native_window,
        {ui::EventType::kMouseMoved, ui::EventType::kMousePressed,
         ui::EventType::kTouchPressed, ui::EventType::kTouchMoved,
         ui::EventType::kKeyPressed});
  }

  void Stop() {
    hide_timer_.Stop();
    StopExitPoll();
    monitor_.reset();
  }

  void CancelHideTimer() { hide_timer_.Stop(); }

  void StartExitPoll() {
    outside_since_.reset();
    if (!zan::ShouldRunCompactHoverExitWatchdog(reveal_source_)) {
      exit_poll_timer_.Stop();
      return;
    }
    if (!exit_poll_timer_.IsRunning()) {
      exit_poll_timer_.Start(
          FROM_HERE, base::Milliseconds(100),
          base::BindRepeating(&ZanCompactHoverMonitor::CheckCompactExit,
                              base::Unretained(this)));
    }
  }

  void StopExitPoll() {
    exit_poll_timer_.Stop();
    outside_since_.reset();
    last_hovered_max_button_ = false;
    reveal_source_ = zan::CompactRevealSource::kNone;
  }

  void OnEvent(const ui::Event& event) override {
    if (!frame_view_->IsZanCompactTopbarMode()) {
      hide_timer_.Stop();
      StopExitPoll();
      return;
    }
    if (event.type() == ui::EventType::kKeyPressed) {
      const ui::KeyEvent* key = event.AsKeyEvent();
      if (key->is_repeat()) {
        return;
      }
      if (key->key_code() == ui::VKEY_Y && key->IsAltDown() &&
          key->IsShiftDown() && !key->IsControlDown()) {
        hide_timer_.Stop();
        const bool next = !frame_view_->zan_compact_revealed_;
        reveal_source_ = next ? zan::CompactRevealSource::kKeyboard
                              : zan::CompactRevealSource::kNone;
        frame_view_->SetZanCompactTopbarRevealed(next);
      } else if (key->key_code() == ui::VKEY_ESCAPE &&
                 frame_view_->zan_compact_revealed_) {
        hide_timer_.Stop();
        reveal_source_ = zan::CompactRevealSource::kNone;
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }
    if (!event.IsLocatedEvent()) {
      return;
    }
    gfx::Point pt = event.AsLocatedEvent()->root_location();
    views::View::ConvertPointFromScreen(frame_view_, &pt);
    const gfx::Rect bar_visual =
        frame_view_->GetMirroredRect(frame_view_->GetZanCompactTopbarBounds());

    if (event.type() == ui::EventType::kTouchPressed ||
        event.type() == ui::EventType::kTouchMoved) {
      const bool in_x =
          pt.x() >= bar_visual.x() && pt.x() < bar_visual.right();
      constexpr int kTouchRevealEdgeHeight = 16;
      if (!frame_view_->zan_compact_revealed_) {
        if (in_x && pt.y() >= frame_view_->WindowTopY() &&
            pt.y() <= frame_view_->WindowTopY() + kTouchRevealEdgeHeight) {
          hide_timer_.Stop();
          reveal_source_ = zan::CompactRevealSource::kTouch;
          frame_view_->SetZanCompactTopbarRevealed(true);
        }
      } else if (event.type() == ui::EventType::kTouchPressed &&
                 !bar_visual.Contains(pt)) {
        hide_timer_.Stop();
        reveal_source_ = zan::CompactRevealSource::kNone;
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }

    if (event.type() == ui::EventType::kMousePressed) {
      if (frame_view_->zan_compact_revealed_ && !bar_visual.Contains(pt)) {
        hide_timer_.Stop();
        reveal_source_ = zan::CompactRevealSource::kNone;
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }

    if (event.type() == ui::EventType::kMouseMoved) {
      const bool in_x =
          pt.x() >= bar_visual.x() && pt.x() < bar_visual.right();
      if (!frame_view_->zan_compact_revealed_) {
        if (in_x && pt.y() >= frame_view_->WindowTopY() &&
            pt.y() <= frame_view_->WindowTopY() +
                          kZanCompactRevealTriggerHeight) {
          hide_timer_.Stop();
          reveal_source_ = zan::CompactRevealSource::kHover;
          frame_view_->SetZanCompactTopbarRevealed(true);
        }
      } else if (zan::ShouldRunCompactHoverExitWatchdog(reveal_source_)) {
        UpdateMaxButtonHoverState(pt);
        const bool keep_open = zan::ShouldKeepCompactHeaderOpen(
            {pt.x(), pt.y(), frame_view_->WindowTopY(),
             ToCompactRect(bar_visual), kZanCompactHideHysteresis,
             /*in_snap_layouts_zone=*/false});
        if (keep_open) {
          hide_timer_.Stop();
          outside_since_.reset();
        } else if (!hide_timer_.IsRunning()) {
          hide_timer_.Start(
              FROM_HERE, kZanCompactHideDelay,
              base::BindOnce(&ZanCompactHoverMonitor::OnHideTimerFired,
                             base::Unretained(this)));
        }
      }
    }
  }

 private:
  void UpdateMaxButtonHoverState(const gfx::Point& pt_in_frame) {
    if (!frame_view_->caption_button_container_ ||
        !frame_view_->caption_button_container_->GetVisible()) {
      last_hovered_max_button_ = false;
      return;
    }
    gfx::Point local = pt_in_frame;
    views::View::ConvertPointToTarget(
        frame_view_, frame_view_->caption_button_container_, &local);
    if (frame_view_->caption_button_container_->HitTestPoint(local)) {
      last_hovered_max_button_ =
          frame_view_->caption_button_container_->NonClientHitTest(local) ==
          HTMAXBUTTON;
    } else if (pt_in_frame.y() < frame_view_->WindowTopY() ||
               pt_in_frame.y() <
                   frame_view_->GetZanCompactTopbarBounds().bottom()) {
      // Bar vertical span is half-open [top, bottom()); keep
      // last_hovered_max_button_ intact at y == bottom() and below so slow
      // pixel-by-pixel travel from Maximize into the Win11 Snap Layouts flyout
      // never clears the history flag on the first row beneath the bar.
      last_hovered_max_button_ = false;
    }
  }

  bool EvaluateLiveCursorShouldKeepOpen() const {
    gfx::Point cursor = display::Screen::Get()->GetCursorScreenPoint();
    views::View::ConvertPointFromScreen(frame_view_, &cursor);
    const gfx::Rect bar_visual =
        frame_view_->GetMirroredRect(frame_view_->GetZanCompactTopbarBounds());

    bool cursor_on_external_window = false;
    POINT screen_px{};
    if (::GetCursorPos(&screen_px)) {
      HWND over = ::WindowFromPoint(screen_px);
      HWND over_root = over ? ::GetAncestor(over, GA_ROOT) : nullptr;
      HWND self_hwnd = frame_view_->GetWidget()
                           ? views::HWNDForWidget(frame_view_->GetWidget())
                           : nullptr;
      cursor_on_external_window =
          (over_root != nullptr && over_root != self_hwnd);
    }

    zan::CompactHeaderRect cap_rect;
    if (frame_view_->caption_button_container_) {
      cap_rect = ToCompactRect(frame_view_->GetMirroredRect(
          frame_view_->caption_button_container_->bounds()));
    }
    const bool in_snap_zone = zan::IsInWin11SnapLayoutsZone(
        last_hovered_max_button_, cursor_on_external_window, cap_rect,
        bar_visual.bottom(), cursor.x(), cursor.y(), base::i18n::IsRTL());
    return zan::ShouldKeepCompactHeaderOpen(
        {cursor.x(), cursor.y(), frame_view_->WindowTopY(),
         ToCompactRect(bar_visual), kZanCompactHideHysteresis, in_snap_zone});
  }

  void OnHideTimerFired() {
    if (!frame_view_->IsZanCompactTopbarMode() ||
        !frame_view_->zan_compact_revealed_) {
      StopExitPoll();
      return;
    }
    if (!zan::ShouldRunCompactHoverExitWatchdog(reveal_source_)) {
      exit_poll_timer_.Stop();
      outside_since_.reset();
      return;
    }
    if (EvaluateLiveCursorShouldKeepOpen()) {
      outside_since_.reset();
      return;
    }
    outside_since_.reset();
    frame_view_->SetZanCompactTopbarRevealed(false);
  }

  void CheckCompactExit() {
    if (!frame_view_->IsZanCompactTopbarMode() ||
        !frame_view_->zan_compact_revealed_) {
      StopExitPoll();
      return;
    }
    if (!zan::ShouldRunCompactHoverExitWatchdog(reveal_source_)) {
      exit_poll_timer_.Stop();
      outside_since_.reset();
      return;
    }
    if (EvaluateLiveCursorShouldKeepOpen()) {
      hide_timer_.Stop();
      outside_since_.reset();
      return;
    }
    const base::TimeTicks now = base::TimeTicks::Now();
    if (!outside_since_) {
      outside_since_ = now;
      return;
    }
    if (now - *outside_since_ >= kZanCompactHideDelay) {
      hide_timer_.Stop();
      outside_since_.reset();
      frame_view_->SetZanCompactTopbarRevealed(false);
    }
  }

  raw_ptr<BrowserFrameViewWin> frame_view_;
  std::unique_ptr<views::EventMonitor> monitor_;
  base::OneShotTimer hide_timer_;
  base::RepeatingTimer exit_poll_timer_;
  std::optional<base::TimeTicks> outside_since_;
  bool last_hovered_max_button_ = false;
  zan::CompactRevealSource reveal_source_ = zan::CompactRevealSource::kNone;
};`;

    // V8 -> V9: the bar redraws the web card's top corners under its bottom edge.
    const applyV8ToV9 = (s) => {
      let r = s;
      if (!r.includes('#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"')) {
        r = replaceOnce(
          r,
          '#include "chrome/browser/ui/zan/zan_compact_header_policy.h"',
          '#include "chrome/browser/ui/zan/zan_compact_header_policy.h"\n#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"',
          "frame_view_win_cc:v9_includes"
        );
      }
      const v8HeaderRe = /\/\/ ZAN_COMPACT_TOPBAR_WIN_V8[\s\S]*?class BrowserFrameViewWin::ZanCompactHoverMonitor/;
      if (v8HeaderRe.test(r)) {
        r = r.replace(v8HeaderRe, () =>
          v9ClassesBlock.slice(0, v9ClassesBlock.indexOf("class BrowserFrameViewWin::ZanCompactHoverMonitor")) +
            "class BrowserFrameViewWin::ZanCompactHoverMonitor"
        );
      }
      if (!r.includes("// ZAN_COMPACT_TOPBAR_WIN_V9")) {
        throw new Error("Anchor not found (frame_view_win_cc:v9_classes_block)");
      }
      return r;
    };

    const applyV7ToV8 = (s) => {
      let r = s;
      const v7HeaderRe = /\/\/ ZAN_COMPACT_TOPBAR_WIN_V7[\s\S]*?class BrowserFrameViewWin::ZanCompactHoverMonitor/;
      if (v7HeaderRe.test(r)) {
        r = r.replace(
          v7HeaderRe,
          v9ClassesBlock.slice(0, v9ClassesBlock.indexOf("class BrowserFrameViewWin::ZanCompactHoverMonitor")) +
            "class BrowserFrameViewWin::ZanCompactHoverMonitor"
        );
      }
      if (!r.includes("SkColor BrowserFrameViewWin::GetFrameColor(")) {
        const v6Titlebar = `SkColor BrowserFrameViewWin::GetTitlebarColor() const {
  if (zan::IsShellEnabled() && GetBrowserView()) {
    if (auto argb = zan::GetFrameColorForBrowser(GetBrowserView()->browser())) {
      return static_cast<SkColor>(*argb);
    }
  }
  return GetFrameColor(BrowserFrameActiveState::kUseCurrent);
}`;
        const v8FrameAndTitlebar = `SkColor BrowserFrameViewWin::GetFrameColor(
    BrowserFrameActiveState active_state) const {
  if (zan::IsShellEnabled() && GetBrowserView()) {
    if (auto argb = zan::GetFrameColorForBrowser(GetBrowserView()->browser())) {
      const SkColor c = static_cast<SkColor>(*argb);
      if (SkColorGetA(c) == SK_AlphaOPAQUE) {
        return c;
      }
    }
  }
  return BrowserFrameView::GetFrameColor(active_state);
}

SkColor BrowserFrameViewWin::GetTitlebarColor() const {
  return GetFrameColor(BrowserFrameActiveState::kUseCurrent);
}`;
        r = replaceOnce(
          r,
          v6Titlebar,
          v8FrameAndTitlebar,
          "frame_view_win_cc:v8_get_frame_color"
        );
      }
      return applyV8ToV9(r);
    };

    const applyV6ToV7 = (s) => {
      let r = s;
      if (!r.includes('#include "chrome/browser/ui/zan/zan_compact_header_policy.h"')) {
        r = replaceOnce(
          r,
          '#include "chrome/browser/ui/zan/zan_win_layout_policy.h"',
          `#include <optional>
#include "base/i18n/rtl.h"
#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/scoped_layer_animation_settings.h"
#include "ui/display/screen.h"
#include "ui/gfx/animation/tween.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/views/win/hwnd_util.h"`,
          "frame_view_win_cc:v7_includes"
        );
      }

      const v6ClassesRe = /\/\/ ZAN_COMPACT_TOPBAR_WIN_V6[\s\S]*?class BrowserFrameViewWin::ZanCompactHoverMonitor[\s\S]*?\n\};/;
      if (v6ClassesRe.test(r)) {
        r = r.replace(v6ClassesRe, v9ClassesBlock);
      } else {
        throw new Error("Anchor not found (frame_view_win_cc:v7_classes_block)");
      }

      const v6Dtor = `BrowserFrameViewWin::~BrowserFrameViewWin() {
  UnregisterZanWinFrameColorSub(this);
  zan_compact_hover_monitor_.reset();
}`;
      const v7Dtor = `BrowserFrameViewWin::~BrowserFrameViewWin() {
  zan_compact_hide_anim_timer_.Stop();
  UnregisterZanWinFrameColorSub(this);
  zan_compact_hover_monitor_.reset();
}`;
      if (r.includes(v6Dtor)) {
        r = replaceOnce(r, v6Dtor, v7Dtor, "frame_view_win_cc:v7_dtor");
      }

      const v6Removed = `void BrowserFrameViewWin::RemovedFromWidget() {
  UnregisterZanWinFrameColorSub(this);
  zan_compact_hover_monitor_.reset();`;
      const v7Removed = `void BrowserFrameViewWin::RemovedFromWidget() {
  zan_compact_hide_anim_timer_.Stop();
  UnregisterZanWinFrameColorSub(this);
  zan_compact_hover_monitor_.reset();`;
      if (r.includes(v6Removed)) {
        r = replaceOnce(r, v6Removed, v7Removed, "frame_view_win_cc:v7_removed_timer");
      }

      const v6TopbarBounds = `gfx::Rect BrowserFrameViewWin::GetZanCompactTopbarBounds() const {
  int leading_x = 0;
  if (views::View* shell =
          GetBrowserView()->GetViewByID(zan::kZanShellViewId)) {
    views::View* sidebar = shell->parent() ? shell->parent() : shell;
    if (sidebar->IsDrawn() && !sidebar->bounds().IsEmpty()) {
      const gfx::Rect sidebar_in_frame = views::View::ConvertRectToTarget(
          sidebar, this, sidebar->GetLocalBounds());
      leading_x = std::clamp(sidebar_in_frame.right(), 0, width());
    }
  }
  return gfx::Rect(leading_x, WindowTopY(), std::max(0, width() - leading_x),
                   zan::kZanCompactTopbarHeight);
}`;
      const v7TopbarBounds = `gfx::Rect BrowserFrameViewWin::GetZanCompactTopbarBounds() const {
  zan::CompactHeaderRect sidebar_visual;
  bool has_visible_sidebar = false;
  if (views::View* shell =
          GetBrowserView()->GetViewByID(zan::kZanShellViewId)) {
    views::View* sidebar = shell->parent() ? shell->parent() : shell;
    if (sidebar->IsDrawn() && !sidebar->bounds().IsEmpty()) {
      const gfx::Rect sidebar_in_frame = views::View::ConvertRectToTarget(
          sidebar, this, sidebar->GetLocalBounds());
      sidebar_visual = ToCompactRect(sidebar_in_frame);
      has_visible_sidebar = true;
    }
  }
  const zan::CompactHeaderRect logical = zan::ComputeCompactHeaderLogicalBounds(
      width(), WindowTopY(), zan::kZanCompactTopbarHeight, sidebar_visual,
      has_visible_sidebar, base::i18n::IsRTL());
  return gfx::Rect(logical.x, logical.y, logical.width, logical.height);
}`;
      if (r.includes(v6TopbarBounds)) {
        r = replaceOnce(r, v6TopbarBounds, v7TopbarBounds, "frame_view_win_cc:v7_rtl_topbar_bounds");
      }

      const v6RevealedHit = `    const gfx::Rect compact_visual =
        GetMirroredRect(zan_compact_topbar_->bounds());
    if (compact_visual.Contains(point)) {`;
      const v7RevealedHit = `    const gfx::Point topbar_point =
        ConvertPointToTarget(parent(), zan_compact_topbar_, point);
    if (zan_compact_topbar_->GetLocalBounds().Contains(topbar_point)) {`;
      if (r.includes(v6RevealedHit)) {
        r = replaceOnce(r, v6RevealedHit, v7RevealedHit, "frame_view_win_cc:v7_revealed_nchit_transform");
      }

      const v6FallbackCaptionHit = `  // Then see if the point is within any of the window controls.
  const gfx::Point local_point =
      ConvertPointToTarget(parent(), caption_button_container_, point);
  if (caption_button_container_->HitTestPoint(local_point)) {
    const int hit_test_result =
        caption_button_container_->NonClientHitTest(local_point);
    if (hit_test_result != HTNOWHERE) {
      return hit_test_result;
    }
  }`;
      const v7FallbackCaptionHit = `  // During slide-out animation, absorb clicks over the visible fading bar so
  // neither the disabled caption buttons nor the underlying webpage receive them.
  if (IsZanCompactTopbarMode() && !zan_compact_revealed_ &&
      zan_compact_topbar_ && zan_compact_topbar_->GetVisible() &&
      zan_compact_topbar_->GetLocalBounds().Contains(
          ConvertPointToTarget(parent(), zan_compact_topbar_, point))) {
    return HTCLIENT;
  }

  // Then see if the point is within any of the window controls.
  if (!IsZanCompactTopbarMode() || zan_compact_revealed_) {
    const gfx::Point local_point =
        ConvertPointToTarget(parent(), caption_button_container_, point);
    if (caption_button_container_->HitTestPoint(local_point)) {
      const int hit_test_result =
          caption_button_container_->NonClientHitTest(local_point);
      if (hit_test_result != HTNOWHERE) {
        return hit_test_result;
      }
    }
  }`;
      if (r.includes(v6FallbackCaptionHit)) {
        r = replaceOnce(r, v6FallbackCaptionHit, v7FallbackCaptionHit, "frame_view_win_cc:v7_slideout_nchit_guard");
      }

      const v6RevealAndAppear = `void BrowserFrameViewWin::SetZanCompactTopbarRevealed(bool revealed) {
  if (!IsZanCompactTopbarMode() ||
      (GetBrowserView() && zan::IsMemberBrowser(GetBrowserView()->browser()))) {
    revealed = false;
  }
  if (zan_compact_revealed_ == revealed) {
    return;
  }
  zan_compact_revealed_ = revealed;
  if (!revealed && zan_compact_hover_monitor_) {
    zan_compact_hover_monitor_->CancelHideTimer();
  }
  if (zan_compact_topbar_) {
    if (revealed) {
      zan_compact_topbar_->SetBoundsRect(GetZanCompactTopbarBounds());
      UpdateZanCompactTopbarAppearance();
    }
    zan_compact_topbar_->SetVisible(revealed);
  }
  if (caption_button_container_ && IsZanCompactTopbarMode()) {
    caption_button_container_->SetVisible(revealed);
  }
  SchedulePaint();
}

void BrowserFrameViewWin::UpdateZanCompactTopbarAppearance() {
  if (!zan_compact_topbar_ || !GetColorProvider()) {
    return;
  }
  const SkColor bg = GetTitlebarColor();
  const auto custom_argb =
      GetBrowserView()
          ? zan::GetFrameColorForBrowser(GetBrowserView()->browser())
          : std::nullopt;
  const SkColor fg =
      custom_argb
          ? static_cast<SkColor>(zan::PickCompactHeaderForegroundArgb(*custom_argb))
          : GetCaptionColor(BrowserFrameActiveState::kUseCurrent);
  const SkColor border =
      custom_argb
          ? static_cast<SkColor>(zan::PickCompactHeaderBorderArgb(*custom_argb))
          : GetColorProvider()->GetColor(kColorToolbarContentAreaSeparator);
  const int caption_w = caption_button_container_
                            ? caption_button_container_->GetPreferredSize().width()
                            : 0;
  zan_compact_topbar_->UpdateAppearance(
      bg, fg, border, GetBrowserView()->GetWindowTitle(), caption_w);
  if (caption_button_container_) {
    caption_button_container_->SetZanCompactMode(true);
  }
}`;
      const v7RevealAndAppear = `void BrowserFrameViewWin::SetZanCompactTopbarRevealed(bool revealed) {
  const bool compact_mode =
      IsZanCompactTopbarMode() &&
      (!GetBrowserView() || !zan::IsMemberBrowser(GetBrowserView()->browser()));
  if (!compact_mode) {
    revealed = false;
  }
  if (zan_compact_revealed_ == revealed) {
    return;
  }
  zan_compact_revealed_ = revealed;
  if (revealed) {
    zan_compact_hide_anim_timer_.Stop();
    if (zan_compact_hover_monitor_) {
      zan_compact_hover_monitor_->CancelHideTimer();
      zan_compact_hover_monitor_->StartExitPoll();
    }
    const gfx::Rect bar_bounds = GetZanCompactTopbarBounds();
    const bool snap_start =
        zan_compact_topbar_ && !zan_compact_topbar_->GetVisible();
    if (zan_compact_topbar_) {
      zan_compact_topbar_->SetBoundsRect(bar_bounds);
      UpdateZanCompactTopbarAppearance();
      zan_compact_topbar_->SetVisible(true);
      AnimateCompactLayer(zan_compact_topbar_->layer(), /*reveal=*/true,
                          bar_bounds.height(), snap_start);
    }
    if (caption_button_container_) {
      if (!caption_button_container_->layer()) {
        caption_button_container_->SetPaintToLayer();
        caption_button_container_->layer()->SetFillsBoundsOpaquely(false);
      }
      caption_button_container_->SetCanProcessEventsWithinSubtree(true);
      caption_button_container_->SetVisible(true);
      AnimateCompactLayer(caption_button_container_->layer(), /*reveal=*/true,
                          bar_bounds.height(), snap_start);
    }
  } else {
    if (zan_compact_hover_monitor_) {
      zan_compact_hover_monitor_->CancelHideTimer();
      zan_compact_hover_monitor_->StopExitPoll();
    }
    if (!compact_mode) {
      HideCompactTopbarAfterAnimation();
    } else {
      const int h = zan_compact_topbar_ && zan_compact_topbar_->height() > 0
                        ? zan_compact_topbar_->height()
                        : zan::kZanCompactTopbarHeight;
      if (zan_compact_topbar_ && zan_compact_topbar_->GetVisible()) {
        AnimateCompactLayer(zan_compact_topbar_->layer(), /*reveal=*/false, h,
                            /*snap_start=*/false);
      }
      if (caption_button_container_) {
        caption_button_container_->SetCanProcessEventsWithinSubtree(false);
        if (caption_button_container_->GetVisible() &&
            caption_button_container_->layer()) {
          AnimateCompactLayer(caption_button_container_->layer(),
                              /*reveal=*/false, h, /*snap_start=*/false);
        }
      }
      zan_compact_hide_anim_timer_.Start(
          FROM_HERE, base::Milliseconds(zan::kZanCompactHideAnimMs + 10),
          base::BindOnce(&BrowserFrameViewWin::HideCompactTopbarAfterAnimation,
                         base::Unretained(this)));
    }
  }
  SchedulePaint();
}

void BrowserFrameViewWin::HideCompactTopbarAfterAnimation() {
  zan_compact_hide_anim_timer_.Stop();
  if (zan_compact_revealed_) {
    return;
  }
  if (zan_compact_topbar_) {
    zan_compact_topbar_->SetVisible(false);
    ResetCompactLayerState(zan_compact_topbar_->layer());
  }
  if (caption_button_container_) {
    if (IsZanCompactTopbarMode()) {
      caption_button_container_->SetCanProcessEventsWithinSubtree(false);
      caption_button_container_->SetVisible(false);
    } else {
      caption_button_container_->SetCanProcessEventsWithinSubtree(true);
    }
    ResetCompactLayerState(caption_button_container_->layer());
  }
  SchedulePaint();
}

void BrowserFrameViewWin::UpdateZanCompactTopbarAppearance() {
  if (!zan_compact_topbar_ || !GetColorProvider()) {
    return;
  }
  zan_compact_topbar_->UpdateAppearance(GetTitlebarColor());
  if (caption_button_container_) {
    caption_button_container_->SetZanCompactMode(true);
  }
}`;
      if (r.includes(v6RevealAndAppear)) {
        r = replaceOnce(r, v6RevealAndAppear, v7RevealAndAppear, "frame_view_win_cc:v7_reveal_appear");
      }

      const v6LayoutCap = `  if (IsZanCompactTopbarMode()) {
    caption_button_container_->SetZanCompactMode(true);
    caption_button_container_->SetBounds(width() - preferred_size.width(),
                                         WindowTopY(), preferred_size.width(),
                                         zan::kZanCompactTopbarHeight);
    caption_button_container_->SetVisible(zan_compact_revealed_);
    if (zan_compact_topbar_) {
      zan_compact_topbar_->SetBoundsRect(GetZanCompactTopbarBounds());
      UpdateZanCompactTopbarAppearance();
      zan_compact_topbar_->SetVisible(zan_compact_revealed_);
    }
    return;
  }

  zan_compact_revealed_ = false;
  if (zan_compact_hover_monitor_) {
    zan_compact_hover_monitor_->CancelHideTimer();
  }
  caption_button_container_->SetZanCompactMode(false);
  if (zan_compact_topbar_) {
    zan_compact_topbar_->SetVisible(false);
  }`;
      const v7LayoutCap = `  if (IsZanCompactTopbarMode()) {
    const bool keep_visible =
        zan_compact_revealed_ || zan_compact_hide_anim_timer_.IsRunning();
    caption_button_container_->SetZanCompactMode(true);
    caption_button_container_->SetBounds(width() - preferred_size.width(),
                                         WindowTopY(), preferred_size.width(),
                                         zan::kZanCompactTopbarHeight);
    caption_button_container_->SetCanProcessEventsWithinSubtree(
        zan_compact_revealed_);
    caption_button_container_->SetVisible(keep_visible);
    if (zan_compact_topbar_) {
      zan_compact_topbar_->SetBoundsRect(GetZanCompactTopbarBounds());
      UpdateZanCompactTopbarAppearance();
      zan_compact_topbar_->SetVisible(keep_visible);
    }
    return;
  }

  zan_compact_revealed_ = false;
  zan_compact_hide_anim_timer_.Stop();
  if (zan_compact_hover_monitor_) {
    zan_compact_hover_monitor_->CancelHideTimer();
    zan_compact_hover_monitor_->StopExitPoll();
  }
  caption_button_container_->SetZanCompactMode(false);
  caption_button_container_->SetCanProcessEventsWithinSubtree(true);
  ResetCompactLayerState(caption_button_container_->layer());
  if (zan_compact_topbar_) {
    zan_compact_topbar_->SetVisible(false);
    ResetCompactLayerState(zan_compact_topbar_->layer());
  }`;
      if (r.includes(v6LayoutCap)) {
        r = replaceOnce(r, v6LayoutCap, v7LayoutCap, "frame_view_win_cc:v7_layout_caption_buttons");
      }

      return applyV7ToV8(r);
    };

    const applyV5ToV6 = (s) => {
      let r = replaceOnce(
        s,
        "// ZAN_COMPACT_TOPBAR_WIN_V5",
        "// ZAN_COMPACT_TOPBAR_WIN_V6",
        "frame_view_win_cc:upgrade_v5_to_v6_marker"
      );
      if (!r.includes('#include "chrome/browser/ui/zan/zan_win_layout_policy.h"')) {
        r = replaceOnce(
          r,
          '#include "chrome/browser/ui/zan/zan_switches.h"',
          '#include <map>\n#include <utility>\n#include "base/no_destructor.h"\n#include "chrome/browser/ui/zan/zan_switches.h"\n#include "chrome/browser/ui/zan/zan_win_layout_policy.h"',
          "frame_view_win_cc:v6_includes"
        );
      }
      if (!r.includes("ZanWinFrameColorSubs")) {
        r = replaceOnce(
          r,
          "constexpr base::TimeDelta kZanCompactHideDelay = base::Milliseconds(220);",
          `constexpr base::TimeDelta kZanCompactHideDelay = base::Milliseconds(220);

std::map<BrowserFrameViewWin*,
         std::pair<const BrowserWindowInterface*, uint64_t>>&
ZanWinFrameColorSubs() {
  static base::NoDestructor<std::map<
      BrowserFrameViewWin*, std::pair<const BrowserWindowInterface*, uint64_t>>>
      subs;
  return *subs;
}

void UnregisterZanWinFrameColorSub(BrowserFrameViewWin* view) {
  auto& subs = ZanWinFrameColorSubs();
  if (auto it = subs.find(view); it != subs.end()) {
    zan::UnregisterFrameColorChangedCallback(it->second.first,
                                             it->second.second);
    subs.erase(it);
  }
}`,
          "frame_view_win_cc:v6_subs_map"
        );
      }
      if (!r.includes("UnregisterZanWinFrameColorSub(this);")) {
        r = replaceOnce(
          r,
          "BrowserFrameViewWin::~BrowserFrameViewWin() {\n  zan_compact_hover_monitor_.reset();\n}",
          `BrowserFrameViewWin::~BrowserFrameViewWin() {
  UnregisterZanWinFrameColorSub(this);
  zan_compact_hover_monitor_.reset();
}`,
          "frame_view_win_cc:v6_dtor_erase"
        );
      }
      if (!r.includes("ZanWinFrameColorSubs()[this]")) {
        r = replaceOnce(
          r,
          `  if (zan::IsShellEnabled() && GetWidget() &&
      (!GetBrowserView() || !zan::IsMemberBrowser(GetBrowserView()->browser()))) {
    zan_compact_hover_monitor_ = std::make_unique<ZanCompactHoverMonitor>(this);
    zan_compact_hover_monitor_->Start(GetWidget()->GetNativeWindow());
  }`,
          `  if (zan::IsShellEnabled() && GetWidget() &&
      (!GetBrowserView() || !zan::IsMemberBrowser(GetBrowserView()->browser()))) {
    zan_compact_hover_monitor_ = std::make_unique<ZanCompactHoverMonitor>(this);
    zan_compact_hover_monitor_->Start(GetWidget()->GetNativeWindow());
    if (GetBrowserView()) {
      UnregisterZanWinFrameColorSub(this);
      const BrowserWindowInterface* b = GetBrowserView()->browser();
      const uint64_t token = zan::RegisterFrameColorChangedCallback(
          b, base::BindRepeating(
                 [](BrowserFrameViewWin* self) {
                   self->UpdateZanCompactTopbarAppearance();
                   self->SchedulePaint();
                 },
                 base::Unretained(this)));
      ZanWinFrameColorSubs()[this] = {b, token};
    }
  }`,
          "frame_view_win_cc:v6_added_to_widget_sub"
        );
        r = replaceOnce(
          r,
          `void BrowserFrameViewWin::RemovedFromWidget() {
  zan_compact_hover_monitor_.reset();`,
          `void BrowserFrameViewWin::RemovedFromWidget() {
  UnregisterZanWinFrameColorSub(this);
  zan_compact_hover_monitor_.reset();`,
          "frame_view_win_cc:v6_removed_from_widget_sub"
        );
      }
      if (!r.includes("zan::GetFrameColorForBrowser(GetBrowserView()->browser())")) {
        r = replaceOnce(
          r,
          `SkColor BrowserFrameViewWin::GetTitlebarColor() const {
  return GetFrameColor(BrowserFrameActiveState::kUseCurrent);
}`,
          `SkColor BrowserFrameViewWin::GetTitlebarColor() const {
  if (zan::IsShellEnabled() && GetBrowserView()) {
    if (auto argb = zan::GetFrameColorForBrowser(GetBrowserView()->browser())) {
      return static_cast<SkColor>(*argb);
    }
  }
  return GetFrameColor(BrowserFrameActiveState::kUseCurrent);
}`,
          "frame_view_win_cc:v6_titlebar_color"
        );
      }
      if (!r.includes("zan::PickCompactHeaderForegroundArgb(")) {
        r = replaceOnce(
          r,
          `  const SkColor bg = GetTitlebarColor();
  const SkColor fg = GetCaptionColor(BrowserFrameActiveState::kUseCurrent);
  const SkColor border =
      GetColorProvider()->GetColor(kColorToolbarContentAreaSeparator);`,
          `  const SkColor bg = GetTitlebarColor();
  const auto custom_argb =
      GetBrowserView()
          ? zan::GetFrameColorForBrowser(GetBrowserView()->browser())
          : std::nullopt;
  const SkColor fg =
      custom_argb
          ? static_cast<SkColor>(zan::PickCompactHeaderForegroundArgb(*custom_argb))
          : GetCaptionColor(BrowserFrameActiveState::kUseCurrent);
  const SkColor border =
      custom_argb
          ? static_cast<SkColor>(zan::PickCompactHeaderBorderArgb(*custom_argb))
          : GetColorProvider()->GetColor(kColorToolbarContentAreaSeparator);`,
          "frame_view_win_cc:v6_compact_contrast"
        );
      }
      return applyV6ToV7(r);
    };

    if (out.includes("ZAN_COMPACT_TOPBAR_WIN_V8")) {
      return applyV8ToV9(out);
    }

    if (out.includes("ZAN_COMPACT_TOPBAR_WIN_V7")) {
      return applyV7ToV8(out);
    }

    if (out.includes("ZAN_COMPACT_TOPBAR_WIN_V6")) {
      return applyV6ToV7(out);
    }

    if (out.includes("ZAN_COMPACT_TOPBAR_WIN_V5")) {
      return applyV5ToV6(out);
    }

    // Upgrade V1 -> V2 (adds views metadata) and fall through into V2 -> V4 -> V5.
    if (
      out.includes("// ZAN_COMPACT_TOPBAR_WIN\n") &&
      !out.includes("ZAN_COMPACT_TOPBAR_WIN_V2") &&
      !out.includes("ZAN_COMPACT_TOPBAR_WIN_V3")
    ) {
      out = replaceOnce(
        out,
        "// ZAN_COMPACT_TOPBAR_WIN\n",
        "// ZAN_COMPACT_TOPBAR_WIN_V2\n",
        "frame_view_win_cc:upgrade_v1_to_v2_marker"
      );
      out = replaceOnce(
        out,
        "class BrowserFrameViewWin::ZanCompactTopbarView : public views::View {\n public:",
        "class BrowserFrameViewWin::ZanCompactTopbarView : public views::View {\n  METADATA_HEADER(ZanCompactTopbarView, views::View)\n\n public:",
        "frame_view_win_cc:upgrade_metadata_header"
      );
      out = replaceOnce(
        out,
        "  int trailing_inset_ = 0;\n};\n\nclass BrowserFrameViewWin::ZanCompactHoverMonitor",
        "  int trailing_inset_ = 0;\n};\n\nBEGIN_METADATA(BrowserFrameViewWin, ZanCompactTopbarView)\nEND_METADATA\n\nclass BrowserFrameViewWin::ZanCompactHoverMonitor",
        "frame_view_win_cc:upgrade_begin_metadata"
      );
    }

    // Upgrade V2 -> V4 (adds keyboard Alt+Shift+Y / Esc + touch edge reveal) and fall through to V5.
    if (out.includes("ZAN_COMPACT_TOPBAR_WIN_V2")) {
      out = replaceOnce(
        out,
        "// ZAN_COMPACT_TOPBAR_WIN_V2",
        "// ZAN_COMPACT_TOPBAR_WIN_V4",
        "frame_view_win_cc:upgrade_v2_to_v4_marker"
      );
      if (!out.includes('#include "ui/events/keycodes/keyboard_codes.h"')) {
        out = replaceOnce(
          out,
          '#include "ui/events/event_observer.h"',
          '#include "ui/events/event_observer.h"\n#include "ui/events/keycodes/keyboard_codes.h"',
          "frame_view_win_cc:upgrade_v2_keycodes"
        );
      }
      out = replaceOnce(
        out,
        `    monitor_ = views::EventMonitor::CreateWindowMonitor(
        this, native_window,
        {ui::EventType::kMouseMoved, ui::EventType::kMousePressed});`,
        `    monitor_ = views::EventMonitor::CreateWindowMonitor(
        this, native_window,
        {ui::EventType::kMouseMoved, ui::EventType::kMousePressed,
         ui::EventType::kTouchPressed, ui::EventType::kTouchMoved,
         ui::EventType::kKeyPressed});`,
        "frame_view_win_cc:upgrade_v2_events"
      );
      out = replaceOnce(
        out,
        `    if (!event.IsLocatedEvent()) {
      return;
    }`,
        `    if (event.type() == ui::EventType::kKeyPressed) {
      const ui::KeyEvent* key = event.AsKeyEvent();
      if (key->is_repeat()) {
        return;
      }
      if (key->key_code() == ui::VKEY_Y && key->IsAltDown() &&
          key->IsShiftDown() && !key->IsControlDown()) {
        hide_timer_.Stop();
        frame_view_->SetZanCompactTopbarRevealed(
            !frame_view_->zan_compact_revealed_);
      } else if (key->key_code() == ui::VKEY_ESCAPE &&
                 frame_view_->zan_compact_revealed_) {
        hide_timer_.Stop();
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }
    if (!event.IsLocatedEvent()) {
      return;
    }`,
        "frame_view_win_cc:upgrade_v2_key_handler"
      );
      out = replaceOnce(
        out,
        `    if (event.type() == ui::EventType::kMousePressed) {
      if (frame_view_->zan_compact_revealed_ && !bar_visual.Contains(pt)) {
        hide_timer_.Stop();
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }`,
        `    if (event.type() == ui::EventType::kTouchPressed ||
        event.type() == ui::EventType::kTouchMoved) {
      const bool in_x =
          pt.x() >= bar_visual.x() && pt.x() < bar_visual.right();
      constexpr int kTouchRevealEdgeHeight = 16;
      if (!frame_view_->zan_compact_revealed_) {
        if (in_x && pt.y() >= 0 &&
            pt.y() <= frame_view_->WindowTopY() + kTouchRevealEdgeHeight) {
          hide_timer_.Stop();
          frame_view_->SetZanCompactTopbarRevealed(true);
        }
      } else if (event.type() == ui::EventType::kTouchPressed &&
                 !bar_visual.Contains(pt)) {
        hide_timer_.Stop();
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }

    if (event.type() == ui::EventType::kMousePressed) {
      if (frame_view_->zan_compact_revealed_ && !bar_visual.Contains(pt)) {
        hide_timer_.Stop();
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }`,
        "frame_view_win_cc:upgrade_v2_touch_handler"
      );
    }

    // Upgrade V3 -> V4 (avoids Alt+Shift+T IDC_FOCUS_TOOLBAR conflict + ignores repeats) and fall through to V5.
    if (out.includes("ZAN_COMPACT_TOPBAR_WIN_V3")) {
      out = replaceOnce(
        out,
        "// ZAN_COMPACT_TOPBAR_WIN_V3",
        "// ZAN_COMPACT_TOPBAR_WIN_V4",
        "frame_view_win_cc:upgrade_v3_to_v4_marker"
      );
      out = replaceOnce(
        out,
        `      const ui::KeyEvent* key = event.AsKeyEvent();
      if (key->key_code() == ui::VKEY_T && key->IsAltDown() &&`,
        `      const ui::KeyEvent* key = event.AsKeyEvent();
      if (key->is_repeat()) {
        return;
      }
      if (key->key_code() == ui::VKEY_Y && key->IsAltDown() &&`,
        "frame_view_win_cc:upgrade_v3_key_handler"
      );
    }

    // Upgrade V4 -> V5 (frameless, non-draggable, captionless Route D member browsers on Windows).
    // Fail loud on every missing anchor (no silent skips).
    if (out.includes("ZAN_COMPACT_TOPBAR_WIN_V4")) {
      out = replaceOnce(
        out,
        "// ZAN_COMPACT_TOPBAR_WIN_V4",
        "// ZAN_COMPACT_TOPBAR_WIN_V5",
        "frame_view_win_cc:upgrade_v4_to_v5_marker"
      );
      if (!out.includes('#include "chrome/browser/ui/zan/zan_hooks.h"')) {
        out = replaceOnce(
          out,
          '#include "chrome/browser/ui/zan/zan_switches.h"',
          '#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "chrome/browser/ui/zan/zan_switches.h"',
          "frame_view_win_cc:upgrade_v4_zan_hooks"
        );
      }
      out = replaceOnce(
        out,
        "  if (zan::IsShellEnabled() && GetWidget()) {",
        "  if (zan::IsShellEnabled() && GetWidget() &&\n      (!GetBrowserView() || !zan::IsMemberBrowser(GetBrowserView()->browser()))) {",
        "frame_view_win_cc:upgrade_v4_member_hover"
      );
      out = replaceOnce(
        out,
        "void BrowserFrameViewWin::SetZanCompactTopbarRevealed(bool revealed) {\n  if (!IsZanCompactTopbarMode()) {\n    revealed = false;\n  }",
        "void BrowserFrameViewWin::SetZanCompactTopbarRevealed(bool revealed) {\n  if (!IsZanCompactTopbarMode() ||\n      (GetBrowserView() && zan::IsMemberBrowser(GetBrowserView()->browser()))) {\n    revealed = false;\n  }",
        "frame_view_win_cc:upgrade_v4_member_reveal"
      );
      out = replaceOnce(
        out,
        "int BrowserFrameViewWin::NonClientHitTest(const gfx::Point& point) {",
        `int BrowserFrameViewWin::NonClientHitTest(const gfx::Point& point) {
  if (GetBrowserView() && zan::IsMemberBrowser(GetBrowserView()->browser())) {
    return HTCLIENT;
  }`,
        "frame_view_win_cc:upgrade_v4_member_hittest"
      );
      out = replaceOnce(
        out,
        'void BrowserFrameViewWin::LayoutCaptionButtons() {\n  TRACE_EVENT0("views.frame", "BrowserFrameViewWin::LayoutCaptionButtons");',
        `void BrowserFrameViewWin::LayoutCaptionButtons() {
  TRACE_EVENT0("views.frame", "BrowserFrameViewWin::LayoutCaptionButtons");

  if (GetBrowserView() && zan::IsMemberBrowser(GetBrowserView()->browser())) {
    caption_button_container_->SetVisible(false);
    if (zan_compact_topbar_) {
      zan_compact_topbar_->SetVisible(false);
    }
    return;
  }`,
        "frame_view_win_cc:upgrade_v4_member_captions"
      );
      out = replaceOnce(
        out,
        "void BrowserFrameViewWin::LayoutClientView() {\n  client_view_bounds_ = GetLocalBounds();",
        `void BrowserFrameViewWin::LayoutClientView() {
  client_view_bounds_ = GetLocalBounds();
  if (GetBrowserView() && zan::IsMemberBrowser(GetBrowserView()->browser())) {
    return;
  }`,
        "frame_view_win_cc:upgrade_v4_member_client_view"
      );
      return applyV5ToV6(out);
    }

    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/views/frame/browser_view.h"',
      `#include "base/functional/bind.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "ui/events/event.h"
#include "ui/events/event_observer.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/label.h"
#include "ui/views/event_monitor.h"`,
      "frame_view_win_cc:includes"
    );

    out = replaceOnce(
      out,
      "constexpr int kIconTitleSpacing = 5;\n\n}  // namespace",
      `constexpr int kIconTitleSpacing = 5;
constexpr int kZanCompactRevealTriggerHeight = 5;
constexpr int kZanCompactHideHysteresis = 8;
constexpr base::TimeDelta kZanCompactHideDelay = base::Milliseconds(220);

}  // namespace

// ZAN_COMPACT_TOPBAR_WIN_V5
// Floating auto-reveal compact titlebar strip shown on top-edge hover,
// touch-edge gesture, or Alt+Shift+Y keyboard toggle when Zan hides the
// permanent top toolbar on Windows. Painted to its own layer inside
// BrowserFrameViewWin (between ClientView and caption_button_container_)
// so it overlays WebContents without reflowing the page while preserving
// native HTCAPTION dragging and Windows 11 Snap Layouts.
class BrowserFrameViewWin::ZanCompactTopbarView : public views::View {
  METADATA_HEADER(ZanCompactTopbarView, views::View)

 public:
  ZanCompactTopbarView() {
    SetPaintToLayer();
    SetCanProcessEventsWithinSubtree(false);
    SetVisible(false);

    title_label_ = AddChildView(std::make_unique<views::Label>());
    title_label_->SetSubpixelRenderingEnabled(false);
    title_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    title_label_->SetAutoColorReadabilityEnabled(false);
    title_label_->SetElideBehavior(gfx::ELIDE_TAIL);
    title_label_->SetCanProcessEventsWithinSubtree(false);
  }
  ZanCompactTopbarView(const ZanCompactTopbarView&) = delete;
  ZanCompactTopbarView& operator=(const ZanCompactTopbarView&) = delete;
  ~ZanCompactTopbarView() override = default;

  void UpdateAppearance(SkColor bg_color,
                        SkColor fg_color,
                        SkColor border_color,
                        const std::u16string& title,
                        int trailing_inset) {
    bool changed = false;
    if (!appearance_initialized_ || bg_color != last_bg_color_) {
      last_bg_color_ = bg_color;
      SetBackground(views::CreateSolidBackground(bg_color));
      changed = true;
    }
    if (!appearance_initialized_ || border_color != last_border_color_) {
      last_border_color_ = border_color;
      SetBorder(views::CreateSolidSidedBorder(gfx::Insets::TLBR(0, 0, 1, 0),
                                              border_color));
      changed = true;
    }
    if (!appearance_initialized_ || fg_color != last_fg_color_) {
      last_fg_color_ = fg_color;
      title_label_->SetEnabledColor(fg_color);
      changed = true;
    }
    if (!appearance_initialized_ || title != last_title_) {
      last_title_ = title;
      title_label_->SetText(title);
      changed = true;
    }
    if (!appearance_initialized_ || trailing_inset != trailing_inset_) {
      trailing_inset_ = trailing_inset;
      InvalidateLayout();
      changed = true;
    }
    appearance_initialized_ = true;
    if (changed) {
      SchedulePaint();
    }
  }

  void Layout(PassKey) override {
    constexpr int kLeadingPadding = 12;
    constexpr int kTrailingGap = 8;
    const int avail_w =
        std::max(0, width() - kLeadingPadding - trailing_inset_ - kTrailingGap);
    title_label_->SetBounds(kLeadingPadding, 0, avail_w,
                            std::max(0, height() - 1));
  }

 private:
  raw_ptr<views::Label> title_label_ = nullptr;
  bool appearance_initialized_ = false;
  SkColor last_bg_color_ = SK_ColorTRANSPARENT;
  SkColor last_fg_color_ = SK_ColorTRANSPARENT;
  SkColor last_border_color_ = SK_ColorTRANSPARENT;
  std::u16string last_title_;
  int trailing_inset_ = 0;
};

BEGIN_METADATA(BrowserFrameViewWin, ZanCompactTopbarView)
END_METADATA

class BrowserFrameViewWin::ZanCompactHoverMonitor : public ui::EventObserver {
 public:
  explicit ZanCompactHoverMonitor(BrowserFrameViewWin* frame_view)
      : frame_view_(frame_view) {}
  ZanCompactHoverMonitor(const ZanCompactHoverMonitor&) = delete;
  ZanCompactHoverMonitor& operator=(const ZanCompactHoverMonitor&) = delete;
  ~ZanCompactHoverMonitor() override { Stop(); }

  void Start(gfx::NativeWindow native_window) {
    Stop();
    if (!native_window) {
      return;
    }
    // Subscribe to mouse moves/presses, touch edge presses/moves, and keyboard
    // Alt+Shift+Y / Esc triggers (kMouseDragged is omitted so text-selection
    // drags to the top edge never pop the bar, and kMouseExited is omitted so
    // Windows 11 Snap Layouts over Maximize never hides caption buttons).
    monitor_ = views::EventMonitor::CreateWindowMonitor(
        this, native_window,
        {ui::EventType::kMouseMoved, ui::EventType::kMousePressed,
         ui::EventType::kTouchPressed, ui::EventType::kTouchMoved,
         ui::EventType::kKeyPressed});
  }

  void Stop() {
    hide_timer_.Stop();
    monitor_.reset();
  }

  void CancelHideTimer() { hide_timer_.Stop(); }

  void OnEvent(const ui::Event& event) override {
    if (!frame_view_->IsZanCompactTopbarMode()) {
      hide_timer_.Stop();
      return;
    }
    if (event.type() == ui::EventType::kKeyPressed) {
      const ui::KeyEvent* key = event.AsKeyEvent();
      if (key->is_repeat()) {
        return;
      }
      if (key->key_code() == ui::VKEY_Y && key->IsAltDown() &&
          key->IsShiftDown() && !key->IsControlDown()) {
        hide_timer_.Stop();
        frame_view_->SetZanCompactTopbarRevealed(
            !frame_view_->zan_compact_revealed_);
      } else if (key->key_code() == ui::VKEY_ESCAPE &&
                 frame_view_->zan_compact_revealed_) {
        hide_timer_.Stop();
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }
    if (!event.IsLocatedEvent()) {
      return;
    }
    gfx::Point pt = event.AsLocatedEvent()->root_location();
    views::View::ConvertPointFromScreen(frame_view_, &pt);
    const gfx::Rect bar_visual =
        frame_view_->GetMirroredRect(frame_view_->GetZanCompactTopbarBounds());

    if (event.type() == ui::EventType::kTouchPressed ||
        event.type() == ui::EventType::kTouchMoved) {
      const bool in_x =
          pt.x() >= bar_visual.x() && pt.x() < bar_visual.right();
      constexpr int kTouchRevealEdgeHeight = 16;
      if (!frame_view_->zan_compact_revealed_) {
        if (in_x && pt.y() >= 0 &&
            pt.y() <= frame_view_->WindowTopY() + kTouchRevealEdgeHeight) {
          hide_timer_.Stop();
          frame_view_->SetZanCompactTopbarRevealed(true);
        }
      } else if (event.type() == ui::EventType::kTouchPressed &&
                 !bar_visual.Contains(pt)) {
        hide_timer_.Stop();
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }

    if (event.type() == ui::EventType::kMousePressed) {
      if (frame_view_->zan_compact_revealed_ && !bar_visual.Contains(pt)) {
        hide_timer_.Stop();
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }

    if (event.type() == ui::EventType::kMouseMoved) {
      const bool in_x =
          pt.x() >= bar_visual.x() && pt.x() < bar_visual.right();
      if (!frame_view_->zan_compact_revealed_) {
        if (in_x && pt.y() >= 0 &&
            pt.y() <= frame_view_->WindowTopY() +
                          kZanCompactRevealTriggerHeight) {
          hide_timer_.Stop();
          frame_view_->SetZanCompactTopbarRevealed(true);
        }
      } else {
        if (in_x && pt.y() >= 0 &&
            pt.y() <= bar_visual.bottom() + kZanCompactHideHysteresis) {
          hide_timer_.Stop();
        } else if (!hide_timer_.IsRunning()) {
          hide_timer_.Start(
              FROM_HERE, kZanCompactHideDelay,
              base::BindOnce(&ZanCompactHoverMonitor::OnHideTimerFired,
                             base::Unretained(this)));
        }
      }
    }
  }

 private:
  raw_ptr<BrowserFrameViewWin> frame_view_;
  std::unique_ptr<views::EventMonitor> monitor_;
  base::OneShotTimer hide_timer_;
};`,
      "frame_view_win_cc:compact_classes"
    );

    // Add ZanCompactTopbarView BEFORE caption_button_container_ in constructor
    // so z-order is: ClientView (0) < zan_compact_topbar_ < caption_button_container_.
    out = replaceOnce(
      out,
      "  caption_button_container_ =\n      AddChildView(std::make_unique<BrowserCaptionButtonContainer>(this));\n}\n\nBrowserFrameViewWin::~BrowserFrameViewWin() = default;",
      `  zan_compact_topbar_ =
      AddChildView(std::make_unique<ZanCompactTopbarView>());

  caption_button_container_ =
      AddChildView(std::make_unique<BrowserCaptionButtonContainer>(this));
}

BrowserFrameViewWin::~BrowserFrameViewWin() {
  zan_compact_hover_monitor_.reset();
}`,
      "frame_view_win_cc:ctor_dtor"
    );

    // Refresh compact topbar colors on active-state change, and hide if deactivated.
    out = replaceOnce(
      out,
      `  if (caption_button_container_->layer()) {
    caption_button_container_->SchedulePaint();
  }
}`,
      `  if (IsZanCompactTopbarMode()) {
    if (!ShouldPaintAsActive() && zan_compact_revealed_) {
      SetZanCompactTopbarRevealed(false);
    } else {
      UpdateZanCompactTopbarAppearance();
    }
  }
  if (caption_button_container_->layer()) {
    caption_button_container_->SchedulePaint();
  }
}`,
      "frame_view_win_cc:paint_as_active"
    );

    // Handle NonClientHitTest for revealed compact topbar BEFORE client_view_
    // returns HTCLIENT for the underlying WebContents.
    out = replaceOnce(
      out,
      `  int super_component = BrowserFrameView::NonClientHitTest(point);
  if (super_component != HTNOWHERE) {
    return super_component;
  }`,
      `  int super_component = BrowserFrameView::NonClientHitTest(point);
  if (super_component != HTNOWHERE) {
    return super_component;
  }

  if (IsZanCompactTopbarMode() && zan_compact_revealed_ &&
      zan_compact_topbar_ && zan_compact_topbar_->GetVisible()) {
    const gfx::Rect compact_visual =
        GetMirroredRect(zan_compact_topbar_->bounds());
    if (compact_visual.Contains(point)) {
      // Allow caption buttons (- [] X, including Win11 Snap Layouts via
      // HTMAXBUTTON) to win everywhere except the outermost 1 DIP resize edge.
      if (caption_button_container_->GetVisible() &&
          (IsMaximized() || point.y() >= WindowTopY() + 1)) {
        const gfx::Point local_point =
            ConvertPointToTarget(parent(), caption_button_container_, point);
        if (caption_button_container_->HitTestPoint(local_point)) {
          const int hit_test_result =
              caption_button_container_->NonClientHitTest(local_point);
          if (hit_test_result != HTNOWHERE) {
            return hit_test_result;
          }
        }
      }
      if (!IsMaximized()) {
        constexpr int kCompactResizeCornerWidth = 16;
        const int compact_top_border =
            std::max(1, GetLayoutConstant(LayoutConstant::kTabStripPadding));
        const int resize_component = GetHTComponentForFrame(
            point, gfx::Insets::TLBR(compact_top_border, 0, 0, 0),
            compact_top_border,
            kCompactResizeCornerWidth - FrameBorderThickness(),
            browser_widget()->widget_delegate()->CanResize());
        if (resize_component == HTTOP || resize_component == HTTOPLEFT ||
            resize_component == HTTOPRIGHT) {
          return resize_component;
        }
      }
      return HTCAPTION;
    }
  }`,
      "frame_view_win_cc:non_client_hit_test"
    );

    out = replaceOnce(
      out,
      `void BrowserFrameViewWin::UpdateWindowTitle() {
  LayoutTitleBar();
  if (window_title_ && window_title_->GetVisible()) {
    window_title_->SchedulePaint();
  }
}`,
      `void BrowserFrameViewWin::UpdateWindowTitle() {
  LayoutTitleBar();
  if (window_title_ && window_title_->GetVisible()) {
    window_title_->SchedulePaint();
  }
  if (IsZanCompactTopbarMode() && zan_compact_topbar_) {
    UpdateZanCompactTopbarAppearance();
  }
}`,
      "frame_view_win_cc:update_window_title"
    );

    out = replaceOnce(
      out,
      `void BrowserFrameViewWin::OnThemeChanged() {
  BrowserFrameView::OnThemeChanged();
}`,
      `void BrowserFrameViewWin::OnThemeChanged() {
  BrowserFrameView::OnThemeChanged();
  if (IsZanCompactTopbarMode() && zan_compact_topbar_) {
    UpdateZanCompactTopbarAppearance();
  }
}`,
      "frame_view_win_cc:on_theme_changed"
    );

    out = replaceOnce(
      out,
      `void BrowserFrameViewWin::OnPaint(gfx::Canvas* canvas) {`,
      `void BrowserFrameViewWin::AddedToWidget() {
  BrowserFrameView::AddedToWidget();
  if (zan::IsShellEnabled() && GetWidget() &&
      (!GetBrowserView() || !zan::IsMemberBrowser(GetBrowserView()->browser()))) {
    zan_compact_hover_monitor_ = std::make_unique<ZanCompactHoverMonitor>(this);
    zan_compact_hover_monitor_->Start(GetWidget()->GetNativeWindow());
  }
}

void BrowserFrameViewWin::RemovedFromWidget() {
  zan_compact_hover_monitor_.reset();
  BrowserFrameView::RemovedFromWidget();
}

bool BrowserFrameViewWin::IsZanCompactTopbarMode() const {
  return zan::IsShellEnabled() && GetBrowserView() &&
         GetBrowserView()->ShouldDrawVerticalTabStrip() &&
         !GetBrowserView()->IsToolbarVisible() &&
         !browser_widget()->IsFullscreen() &&
         !GetBrowserView()->IsWindowControlsOverlayEnabled();
}

gfx::Rect BrowserFrameViewWin::GetZanCompactTopbarBounds() const {
  int leading_x = 0;
  if (views::View* shell =
          GetBrowserView()->GetViewByID(zan::kZanShellViewId)) {
    views::View* sidebar = shell->parent() ? shell->parent() : shell;
    if (sidebar->IsDrawn() && !sidebar->bounds().IsEmpty()) {
      const gfx::Rect sidebar_in_frame = views::View::ConvertRectToTarget(
          sidebar, this, sidebar->GetLocalBounds());
      leading_x = std::clamp(sidebar_in_frame.right(), 0, width());
    }
  }
  return gfx::Rect(leading_x, WindowTopY(), std::max(0, width() - leading_x),
                   zan::kZanCompactTopbarHeight);
}

void BrowserFrameViewWin::SetZanCompactTopbarRevealed(bool revealed) {
  if (!IsZanCompactTopbarMode() ||
      (GetBrowserView() && zan::IsMemberBrowser(GetBrowserView()->browser()))) {
    revealed = false;
  }
  if (zan_compact_revealed_ == revealed) {
    return;
  }
  zan_compact_revealed_ = revealed;
  if (!revealed && zan_compact_hover_monitor_) {
    zan_compact_hover_monitor_->CancelHideTimer();
  }
  if (zan_compact_topbar_) {
    if (revealed) {
      zan_compact_topbar_->SetBoundsRect(GetZanCompactTopbarBounds());
      UpdateZanCompactTopbarAppearance();
    }
    zan_compact_topbar_->SetVisible(revealed);
  }
  if (caption_button_container_ && IsZanCompactTopbarMode()) {
    caption_button_container_->SetVisible(revealed);
  }
  SchedulePaint();
}

void BrowserFrameViewWin::UpdateZanCompactTopbarAppearance() {
  if (!zan_compact_topbar_ || !GetColorProvider()) {
    return;
  }
  const SkColor bg = GetTitlebarColor();
  const SkColor fg = GetCaptionColor(BrowserFrameActiveState::kUseCurrent);
  const SkColor border =
      GetColorProvider()->GetColor(kColorToolbarContentAreaSeparator);
  const int caption_w = caption_button_container_
                            ? caption_button_container_->GetPreferredSize().width()
                            : 0;
  zan_compact_topbar_->UpdateAppearance(
      bg, fg, border, GetBrowserView()->GetWindowTitle(), caption_w);
  if (caption_button_container_) {
    caption_button_container_->SetZanCompactMode(true);
  }
}

void BrowserFrameViewWin::OnPaint(gfx::Canvas* canvas) {`,
      "frame_view_win_cc:compact_methods"
    );

    out = replaceOnce(
      out,
      "int BrowserFrameViewWin::NonClientHitTest(const gfx::Point& point) {",
      `int BrowserFrameViewWin::NonClientHitTest(const gfx::Point& point) {
  if (GetBrowserView() && zan::IsMemberBrowser(GetBrowserView()->browser())) {
    return HTCLIENT;
  }`,
      "frame_view_win_cc:member_hittest"
    );

    out = replaceOnce(
      out,
      `void BrowserFrameViewWin::LayoutCaptionButtons() {
  TRACE_EVENT0("views.frame", "BrowserFrameViewWin::LayoutCaptionButtons");

  caption_button_container_->SetVisible(
      !browser_widget()->IsFullscreen() ||
      GetBrowserView()->IsWindowControlsOverlayEnabled());

  const gfx::Size preferred_size =
      caption_button_container_->GetPreferredSize();

  const int height =
      !GetBrowserView()->GetWebAppFrameToolbarPreferredSize().IsEmpty()
          ? (TitlebarHeight(false) - WindowTopY())
          : GetFrameHeight();

  caption_button_container_->SetBounds(width() - preferred_size.width(),
                                       WindowTopY(), preferred_size.width(),
                                       height);
}`,
      `void BrowserFrameViewWin::LayoutCaptionButtons() {
  TRACE_EVENT0("views.frame", "BrowserFrameViewWin::LayoutCaptionButtons");

  if (GetBrowserView() && zan::IsMemberBrowser(GetBrowserView()->browser())) {
    caption_button_container_->SetVisible(false);
    if (zan_compact_topbar_) {
      zan_compact_topbar_->SetVisible(false);
    }
    return;
  }

  const gfx::Size preferred_size =
      caption_button_container_->GetPreferredSize();

  if (IsZanCompactTopbarMode()) {
    caption_button_container_->SetZanCompactMode(true);
    caption_button_container_->SetBounds(width() - preferred_size.width(),
                                         WindowTopY(), preferred_size.width(),
                                         zan::kZanCompactTopbarHeight);
    caption_button_container_->SetVisible(zan_compact_revealed_);
    if (zan_compact_topbar_) {
      zan_compact_topbar_->SetBoundsRect(GetZanCompactTopbarBounds());
      UpdateZanCompactTopbarAppearance();
      zan_compact_topbar_->SetVisible(zan_compact_revealed_);
    }
    return;
  }

  zan_compact_revealed_ = false;
  if (zan_compact_hover_monitor_) {
    zan_compact_hover_monitor_->CancelHideTimer();
  }
  caption_button_container_->SetZanCompactMode(false);
  if (zan_compact_topbar_) {
    zan_compact_topbar_->SetVisible(false);
  }

  caption_button_container_->SetVisible(
      !browser_widget()->IsFullscreen() ||
      GetBrowserView()->IsWindowControlsOverlayEnabled());

  const int height =
      !GetBrowserView()->GetWebAppFrameToolbarPreferredSize().IsEmpty()
          ? (TitlebarHeight(false) - WindowTopY())
          : GetFrameHeight();

  caption_button_container_->SetBounds(width() - preferred_size.width(),
                                       WindowTopY(), preferred_size.width(),
                                       height);
}`,
      "frame_view_win_cc:layout_caption_buttons"
    );

    out = replaceOnce(
      out,
      "void BrowserFrameViewWin::LayoutClientView() {\n  client_view_bounds_ = GetLocalBounds();",
      `void BrowserFrameViewWin::LayoutClientView() {
  client_view_bounds_ = GetLocalBounds();
  if (GetBrowserView() && zan::IsMemberBrowser(GetBrowserView()->browser())) {
    return;
  }`,
      "frame_view_win_cc:member_client_view"
    );

    return applyV5ToV6(out);
  }
);

patchFile(
  "chrome/browser/webauthn/chrome_web_authentication_delegate.cc",
  "ZAN_TOUCHID_KEYCHAIN_GROUP",
  (src) =>
    replaceOnce(
      src,
      '  constexpr char kKeychainAccessGroup[] =\n      MAC_TEAM_IDENTIFIER_STRING "." MAC_BUNDLE_IDENTIFIER_STRING ".webauthn";',
      '  constexpr char kKeychainAccessGroup[] =\n      "D9AAN3VJK8.surf.afk.zan.webauthn";  // ZAN_TOUCHID_KEYCHAIN_GROUP',
      "webauthn:touchid_group"
    )
);

patchFile(
  "components/os_crypt/common/keychain_password_mac.mm",
  "ZAN_MAC_KEYCHAIN_SERVICE_NAME",
  (src) =>
    // Intentional pre-1.0 clean break (explicitly approved by product owner):
    // do not fall back to upstream "Chromium Safe Storage" to avoid Keychain ACL
    // prompts or cross-contamination with standalone Chromium installations.
    replaceOnce(
      src,
      'const char kDefaultServiceName[] = "Chromium Safe Storage";\nconst char kDefaultAccountName[] = "Chromium";',
      'const char kDefaultServiceName[] = "Zan Safe Storage";  // ZAN_MAC_KEYCHAIN_SERVICE_NAME\nconst char kDefaultAccountName[] = "Zan";',
      "os_crypt:zan_keychain_service"
    )
);

patchFile(
  "chrome/app/chrome_exe_main_mac.c",
  "ZAN_LAUNCHER_TRAMPOLINE_V1",
  (src) => {
    let out = replaceOnce(
      src,
      "#include <stdlib.h>",
      "#include <limits.h>\n#include <mach-o/dyld.h>\n#include <stdint.h>\n#include <stdlib.h>\n#include <string.h>\n#include <unistd.h>",
      "chrome_exe_main_mac_c:headers"
    );
    out = replaceOnce(
      out,
      '__attribute__((visibility("default"))) int main(int argc, char* argv[]) {\n  int rv = ChromeMain(argc, argv);',
      `#if !defined(HELPER_EXECUTABLE)
// ZAN_LAUNCHER_TRAMPOLINE_V1: Allows Zan.app to set CFBundleExecutable = Chromium
// so macOS AMFI binds Contents/embedded.provisionprofile (Touch ID WebAuthn)
// directly to the browser executable while delegating update/shell prep to ZanLauncher.
__attribute__((used)) const char kZanLauncherTrampolineMarker[] =
    "ZAN_LAUNCHER_TRAMPOLINE_V1";

static void MaybeExecZanLauncher(int argc, char* argv[]) {
  const char* done = getenv("ZAN_LAUNCHER_DONE");
  if (done && strcmp(done, "1") == 0) {
    unsetenv("ZAN_LAUNCHER_DONE");
    unsetenv("ZAN_UPDATE_APPLIED");
    return;
  }
  for (int i = 1; i < argc; ++i) {
    const char* arg = argv[i];
    if (arg && (strcmp(arg, "--version") == 0 || strcmp(arg, "--help") == 0 ||
                strcmp(arg, "-h") == 0)) {
      return;
    }
  }
  char exec_buf[PATH_MAX];
  uint32_t exec_sz = (uint32_t)sizeof(exec_buf);
  if (_NSGetExecutablePath(exec_buf, &exec_sz) != 0) {
    return;
  }
  char resolved_buf[PATH_MAX];
  const char* self_path = realpath(exec_buf, resolved_buf);
  if (!self_path) {
    self_path = exec_buf;
  }
  const char* slash = strrchr(self_path, '/');
  if (!slash || slash == self_path) {
    return;
  }
  const size_t dir_len = (size_t)(slash - self_path);
  static const char kSuffix[] = "/ZanLauncher";
  if (dir_len + sizeof(kSuffix) > sizeof(exec_buf)) {
    return;
  }
  char launcher_path[PATH_MAX];
  memcpy(launcher_path, self_path, dir_len);
  memcpy(launcher_path + dir_len, kSuffix, sizeof(kSuffix));
  if (access(launcher_path, X_OK) != 0) {
    return;
  }
  execv(launcher_path, argv);
}
#endif

__attribute__((visibility("default"))) int main(int argc, char* argv[]) {
#if !defined(HELPER_EXECUTABLE)
  MaybeExecZanLauncher(argc, argv);
#endif
  int rv = ChromeMain(argc, argv);`,
      "chrome_exe_main_mac_c:launcher_trampoline"
    );
    return out;
  }
);

patchFile(
  "chrome/browser/extensions/api/messaging/launch_context_posix.cc",
  "ZAN_MAC_CHROME_NATIVE_MESSAGING_FALLBACK",
  (src) => {
    let out = replaceOnce(
      src,
      '#include "net/base/file_stream.h"',
      '#include "base/base_paths.h"\n#include "build/build_config.h"\n#include "net/base/file_stream.h"',
      "launch_context_posix:includes"
    );
    out = replaceOnce(
      out,
      '  if (result.empty()) {\n    error_message = "Can\'t find native messaging host " + host_name;\n  }',
      `#if BUILDFLAG(IS_MAC)
  // ZAN_MAC_CHROME_NATIVE_MESSAGING_FALLBACK
  if (result.empty() && allow_user_level_hosts) {
    base::FilePath home_dir;
    if (base::PathService::Get(base::DIR_HOME, &home_dir)) {
      base::FilePath candidate =
          home_dir.AppendASCII("Library/Application Support/Google/Chrome/NativeMessagingHosts")
              .Append(host_name + ".json");
      if (base::PathExists(candidate)) {
        result = candidate;
      }
    }
  }
  if (result.empty()) {
    base::FilePath candidate =
        base::FilePath("/Library/Google/Chrome/NativeMessagingHosts")
            .Append(host_name + ".json");
    if (base::PathExists(candidate)) {
      result = candidate;
    }
  }
#endif

  if (result.empty()) {
    error_message = "Can't find native messaging host " + host_name;
  }`,
      "launch_context_posix:mac_fallback"
    );
    return out;
  }
);

patchFile(
  "tools/grit/grit/node/message.py",
  "ZAN_UI_BRANDING_STRINGS",
  (src) => {
    let out = replaceOnce(
      src,
      "_ELLIPSIS_SYMBOL = '\\u2026'  # Ellipsis",
      `_ELLIPSIS_SYMBOL = '\\u2026'  # Ellipsis

# ZAN_UI_BRANDING_STRINGS
# Rebrand user-facing "Chromium" UI strings to "Zan" across all locales at grit
# translation output time (preserving original .xtb fingerprint IDs and keeping
# Chromium Authors copyright, Chromium open source project attribution,
# ChromiumOS, and developer/URL references intact).
_ZAN_BRAND_SKIP_NAMES = frozenset({
  'IDS_ABOUT_VERSION_COMPANY_NAME',
  'IDS_ABOUT_VERSION_COPYRIGHT',
  'IDS_PRODUCT_OS_NAME',
  'IDS_SHORT_PRODUCT_OS_NAME',
  'IDS_INSTALLED_PRODUCT_OS_NAME',
  'IDS_ABOUT_CROS_VERSION_LICENSE',
  'IDS_ABOUT_CROS_WITH_LINUX_VERSION_LICENSE',
  'IDS_INTERNAL_DEBUG_PAGES_DISABLED_BODY',
})
_ZAN_BRAND_PATTERN = re.compile(
  r'(?<![A-Za-z_.>])Chromium'
  r'(?!(?:OS\\b|\\s+OS\\b|\\s+Authors\\b|\\s+open\\s+source|\\s+developers|\\.[a-z]|<))'
)


def _ApplyZanBranding(name, msg):
  if name in _ZAN_BRAND_SKIP_NAMES or 'COPYRIGHT' in name or 'CREDITS' in name:
    return msg
  return _ZAN_BRAND_PATTERN.sub('Zan', msg)`,
      "grit_message_py:branding_helper"
    );
    out = replaceOnce(
      out,
      "    return msg.replace('[GRITLANGCODE]', lang)",
      `    msg = msg.replace('[GRITLANGCODE]', lang)
    if 'Chromium' in msg:
      msg = _ApplyZanBranding(self.attrs.get('name', ''), msg)
    return msg`,
      "grit_message_py:apply_in_translate"
    );
    return out;
  }
);

patchFile(
  "chrome/browser/ui/views/frame/multi_contents_view.cc",
  "ZAN_EMPTY_TAB_HIDE_CONTENT_V4",
  (src) => {
    const v4HelpersBlock = `namespace {
#if defined(USE_AURA)
constexpr bool kZanUseAuraCornerMask = true;
#else
constexpr bool kZanUseAuraCornerMask = false;
#endif

class ZanBackdropWebContentsObserver : public content::WebContentsObserver {
 public:
  explicit ZanBackdropWebContentsObserver(base::RepeatingClosure on_ready)
      : on_ready_(std::move(on_ready)) {}
  ZanBackdropWebContentsObserver(const ZanBackdropWebContentsObserver&) = delete;
  ZanBackdropWebContentsObserver& operator=(
      const ZanBackdropWebContentsObserver&) = delete;
  ~ZanBackdropWebContentsObserver() override = default;

  void SyncObserved(content::WebContents* contents) {
    if (in_render_view_ready_) {
      return;
    }
    // Always re-register at the tail of WebContents' observer list so that even
    // if ContentsWebView detached & re-attached the same WebContents between
    // two layout syncs, Zan's observer stays strictly AFTER ContentsWebView.
    Observe(nullptr);
    if (contents) {
      Observe(contents);
    }
  }

  void RenderViewReady() override {
    if (!on_ready_ || in_render_view_ready_) {
      return;
    }
    in_render_view_ready_ = true;
    on_ready_.Run();
    in_render_view_ready_ = false;
  }

  void WebContentsDestroyed() override { Observe(nullptr); }

 private:
  base::RepeatingClosure on_ready_;
  bool in_render_view_ready_ = false;
};

struct ZanMcvState {
  raw_ptr<const BrowserWindowInterface> browser = nullptr;
  uint64_t frame_color_token = 0;
  raw_ptr<zan::ZanEmptyCanvasView> empty_canvas = nullptr;
  std::unique_ptr<zan::ZanInsetCornerMasks> corner_masks;
  raw_ptr<zan::SidebarResizeGrip> sidebar_resize_gap = nullptr;
  std::array<std::unique_ptr<ZanBackdropWebContentsObserver>, 2> wc_observers;
  bool mask_enabled = false;
  std::set<uintptr_t> overrode_contents_bgs;
  gfx::RoundedCornersF requested_bg_radii;
};

std::map<const MultiContentsView*, std::unique_ptr<ZanMcvState>>&
ZanMcvStates() {
  static base::NoDestructor<
      std::map<const MultiContentsView*, std::unique_ptr<ZanMcvState>>>
      states;
  return *states;
}

ZanMcvState* GetZanMcvState(const MultiContentsView* view) {
  auto& states = ZanMcvStates();
  auto it = states.find(view);
  return it == states.end() ? nullptr : it->second.get();
}

void DestroyZanMcvState(MultiContentsView* view) {
  auto& states = ZanMcvStates();
  if (auto it = states.find(view); it != states.end()) {
    if (it->second->frame_color_token != 0) {
      zan::UnregisterFrameColorChangedCallback(it->second->browser,
                                               it->second->frame_color_token);
    }
    for (auto& obs : it->second->wc_observers) {
      obs.reset();
    }
    if (it->second->corner_masks) {
      it->second->corner_masks->Detach();
    }
    it->second->empty_canvas = nullptr;
    states.erase(it);
  }
}

bool IsZanBrowserFullscreen(const BrowserView* browser_view) {
  // MultiContentsView registers its frame-color callback inside its constructor
  // before BrowserView::set_browser_widget() runs, and the sidebar's initial
  // setFrameColor RPC can fire synchronously during construction. Guard
  // browser_widget() before calling BrowserView::IsFullscreen() because
  // M159 dereferences browser_widget_->IsFullscreen() unconditionally.
  return browser_view && browser_view->browser_widget() &&
         browser_view->IsFullscreen();
}

bool IsZanInsetActive(const BrowserView* browser_view) {
  return zan::IsShellEnabled() && browser_view &&
         browser_view->GetIsNormalType() &&
         !IsZanBrowserFullscreen(browser_view);
}

std::optional<SkColor> PeekZanSolidFrameColor(const views::View* bg_view,
                                              const BrowserView* browser_view) {
  // Respect custom image themes (LAYER_TEXTURED): never fabricate a solid
  // corner mask color when MultiContentsBackgroundView is not a solid layer.
  if (!bg_view || !bg_view->layer() || !bg_view->layer()->AsSolidColor()) {
    return std::nullopt;
  }
  if (zan::IsShellEnabled() && browser_view) {
    if (auto argb = zan::GetFrameColorForBrowser(browser_view->browser())) {
      const SkColor c = static_cast<SkColor>(*argb);
      if (SkColorGetA(c) == SK_AlphaOPAQUE) {
        return c;
      }
    }
  }
  const SkColor c =
      bg_view->layer()->AsSolidColor()->background_color().toSkColor();
  if (SkColorGetA(c) == SK_AlphaOPAQUE) {
    return c;
  }
  return std::nullopt;
}

void ApplyZanFrameColorToBackground(views::View* bg_view,
                                    BrowserView* browser_view) {
  if (!zan::IsShellEnabled() || !browser_view || !bg_view ||
      !bg_view->layer() || !bg_view->layer()->AsSolidColor()) {
    return;
  }
  if (auto argb = zan::GetFrameColorForBrowser(browser_view->browser())) {
    const SkColor c = static_cast<SkColor>(*argb);
    if (SkColorGetA(c) == SK_AlphaOPAQUE) {
      bg_view->layer()->AsSolidColor()->SetColor(SkColor4f::FromColor(c));
    }
  }
}

bool ShouldUseZanCornerMask(const BrowserView* browser_view,
                            const views::View* bg_view,
                            bool is_in_split) {
  const bool is_normal = browser_view && browser_view->GetIsNormalType();
  const bool is_fullscreen = IsZanBrowserFullscreen(browser_view);
  const bool has_solid =
      PeekZanSolidFrameColor(bg_view, browser_view).has_value();
  return zan::ShouldUseInsetCornerMask(zan::IsShellEnabled(), is_normal,
                                       is_fullscreen, is_in_split, has_solid,
                                       kZanUseAuraCornerMask);
}

gfx::RoundedCornersF ComputeZanClipCorners(
    const BrowserView* browser_view,
    const views::View* bg_view,
    bool is_in_split,
    bool is_active,
    const gfx::RoundedCornersF& split_radii,
    const gfx::RoundedCornersF& fallback_radii) {
  if (is_in_split) {
    return split_radii;
  }
  const bool zan_inset = IsZanInsetActive(browser_view);
  if (!zan_inset) {
    return is_active ? fallback_radii : gfx::RoundedCornersF();
  }
  if (!is_active) {
    return gfx::RoundedCornersF();
  }
  const bool use_mask =
      ShouldUseZanCornerMask(browser_view, bg_view, /*is_in_split=*/false);
  return gfx::RoundedCornersF(
      zan::ComputeHardwareClipRadius(zan::kZanInsetCornerRadius, use_mask));
}

template <typename ContainerVec>
void SyncZanInsetFrameVisuals(MultiContentsView* self,
                              MultiContentsBackgroundView* bg_view,
                              BrowserView* browser_view,
                              const ContainerVec& containers,
                              bool is_in_split,
                              const gfx::RoundedCornersF& split_radii,
                              const gfx::RoundedCornersF& fallback_radii,
                              ContentsWebView* active_contents_view,
                              bool allow_invalidate_layout,
                              bool sync_observers = true) {
  ApplyZanFrameColorToBackground(bg_view, browser_view);
  ZanMcvState* state = GetZanMcvState(self);
  if (!state) {
    return;
  }
  const auto frame_color = PeekZanSolidFrameColor(bg_view, browser_view);
  const bool zan_inset = IsZanInsetActive(browser_view);
  const gfx::RoundedCornersF desired_bg_radii =
      zan_inset ? gfx::RoundedCornersF() : state->requested_bg_radii;
  if (bg_view && bg_view->GetRoundedCorners() != desired_bg_radii) {
    bg_view->SetRoundedCorners(desired_bg_radii);
  }
  const bool use_mask =
      ShouldUseZanCornerMask(browser_view, bg_view, is_in_split);

  // Keep per-slot WebContentsObservers registered AFTER ContentsWebView so
  // ContentsWebView::RenderViewReady() cannot revert the backdrop to white.
  // Never mutate WebContentsObserverList while inside RenderViewReady()
  // (M159 ObserverListPolicy::ALL would re-visit a tail-appended observer).
  if (sync_observers) {
    for (size_t i = 0; i < state->wc_observers.size(); ++i) {
      if (!state->wc_observers[i]) {
        continue;
      }
      content::WebContents* wc =
          (i < containers.size() && containers[i] && containers[i]->contents_view())
              ? containers[i]->contents_view()->web_contents()
              : nullptr;
      state->wc_observers[i]->SyncObserved(zan_inset ? wc : nullptr);
    }
  }

  // ZAN_EMPTY_TAB_HIDE_CONTENT_V4: Single-source-of-truth empty-state
  // visibility + rounded empty-window canvas card. While a Route D member
  // Profile is active over this Host (zan::IsHostContentHiddenByRouteD),
  // Route D owns Host visibility and both ContentsWebView and empty_canvas
  // stay hidden.
  const bool host_hidden_by_route_d =
      browser_view && zan::IsHostContentHiddenByRouteD(browser_view->browser());
  content::WebContents* active_wc =
      active_contents_view ? active_contents_view->web_contents() : nullptr;
  const bool show_empty_canvas = zan::ShouldShowEmptyCanvasCard(
      zan::EmptyCanvasCardInput{
          .shell_enabled = zan::IsShellEnabled(),
          .is_normal_type = browser_view && browser_view->GetIsNormalType(),
          .is_fullscreen = IsZanBrowserFullscreen(browser_view),
          .is_in_split = is_in_split,
          .host_hidden_by_route_d = host_hidden_by_route_d,
          .active_is_placeholder = zan::IsEmptyPlaceholderTab(active_wc),
      });
  if (state->empty_canvas) {
    std::optional<SkColor> canvas_ref_color = frame_color;
    if (!canvas_ref_color.has_value() && zan::IsShellEnabled() && browser_view) {
      if (auto argb = zan::GetFrameColorForBrowser(browser_view->browser())) {
        const SkColor c = static_cast<SkColor>(*argb);
        if (SkColorGetA(c) == SK_AlphaOPAQUE) {
          canvas_ref_color = c;
        }
      }
    }
    const SkColor surface_color =
        canvas_ref_color.has_value()
            ? static_cast<SkColor>(
                  zan::ComputeEmptyCanvasSurfaceColor(*canvas_ref_color))
            : static_cast<SkColor>(zan::kZanFallbackEmptyCanvasColor);
    const SkColor shadow_frame_color =
        canvas_ref_color.value_or(SK_ColorTRANSPARENT);
    state->empty_canvas->UpdatePaintState(
        surface_color, zan::kZanInsetCornerRadius, use_mask,
        shadow_frame_color);
    if (show_empty_canvas) {
      if (allow_invalidate_layout) {
        for (const auto& ccv : containers) {
          if (ccv && ccv->contents_view() == active_contents_view &&
              !ccv->bounds().IsEmpty()) {
            const gfx::Rect& cb = ccv->bounds();
            const zan::InsetRect host_rect =
                (self && self->width() > 0 && self->height() > 0)
                    ? zan::InsetRect{0, 0, self->width(), self->height()}
                    : zan::InsetRect{};
            const zan::EmptyCanvasLayoutSpec ec_layout =
                zan::ComputeEmptyCanvasLayout(
                    host_rect,
                    zan::InsetRect{cb.x(), cb.y(), cb.width(), cb.height()},
                    use_mask);
            state->empty_canvas->SetCardRectInView(ec_layout.card_in_view);
            state->empty_canvas->SetBoundsRect(gfx::Rect(
                ec_layout.view_bounds.x, ec_layout.view_bounds.y,
                ec_layout.view_bounds.w, ec_layout.view_bounds.h));
            break;
          }
        }
      }
      // Show empty_canvas BEFORE hiding placeholder ContentsWebView so
      // ZanInsetCornerMasks / ZanBarCardCutout never transiently dip hidden.
      state->empty_canvas->SetVisible(true);
    }
  }
  for (const auto& ccv : containers) {
    ContentsWebView* cw = ccv ? ccv->contents_view() : nullptr;
    if (!cw) {
      continue;
    }
    content::WebContents* wc = cw->web_contents();
    const auto vis_op = zan::DecideEmptyContentsVisibilityOp(
        zan::IsShellEnabled(),
        browser_view && browser_view->GetIsNormalType(),
        wc != nullptr,
        zan::IsEmptyPlaceholderTab(wc),
        cw->GetVisible(),
        host_hidden_by_route_d);
    if (vis_op == zan::EmptyContentsVisibilityOp::kHide) {
      cw->SetVisible(false);
    } else if (vis_op == zan::EmptyContentsVisibilityOp::kShow) {
      cw->SetVisible(true);
    }
  }
  if (state->empty_canvas && !show_empty_canvas) {
    // Hide empty_canvas AFTER showing real ContentsWebView (or alongside
    // hiding ContentsWebView under Route D).
    state->empty_canvas->SetVisible(false);
  }

  if (zan_inset && frame_color.has_value()) {
    for (const auto& ccv : containers) {
      ContentsWebView* cw = ccv ? ccv->contents_view() : nullptr;
      if (!cw || !cw->layer() || !cw->layer()->AsSolidColor()) {
        continue;
      }
      auto* solid = cw->layer()->AsSolidColor();
      const uintptr_t cw_key = reinterpret_cast<uintptr_t>(cw);
      // Only override opaque WebContents background layers; never clobber an
      // explicitly transparent pane (SetBackgroundVisible(false)).
      if (solid->background_color().fA >= 0.999f) {
        solid->SetColor(SkColor4f::FromColor(*frame_color));
        state->overrode_contents_bgs.insert(cw_key);
      } else {
        state->overrode_contents_bgs.erase(cw_key);
      }
    }
  } else if (!state->overrode_contents_bgs.empty()) {
    for (const auto& ccv : containers) {
      ContentsWebView* cw = ccv ? ccv->contents_view() : nullptr;
      if (cw && state->overrode_contents_bgs.contains(
                    reinterpret_cast<uintptr_t>(cw))) {
        // Respect any upstream SetBackgroundVisible(false) that happened while
        // we were tinted: only restore opaque native white if still opaque.
        const bool still_opaque =
            cw->layer() && cw->layer()->AsSolidColor() &&
            cw->layer()->AsSolidColor()->background_color().fA >= 0.999f;
        if (still_opaque) {
          cw->SetBackgroundVisible(true);
        }
      }
    }
    state->overrode_contents_bgs.clear();
  }

  const bool need_layout = (state->mask_enabled != use_mask);
  state->mask_enabled = use_mask;

  if (state->corner_masks && frame_color.has_value()) {
    state->corner_masks->SetColor(*frame_color);
  }
  if (need_layout) {
    for (const auto& ccv : containers) {
      if (!ccv) {
        continue;
      }
      const bool is_active = ccv->contents_view() == active_contents_view;
      ccv->SetRoundedCorners(ComputeZanClipCorners(
          browser_view, bg_view, is_in_split, is_active, split_radii,
          fallback_radii));
    }
    if (allow_invalidate_layout && self && self->GetWidget()) {
      self->InvalidateLayout();
    }
  }
}
}  // namespace`;

    const applyToV5 = (s) => {
      let r = s;
      if (r.includes("// ZAN_ARC_INSET_FRAME_V5:")) {
        // Already at V5 marker; proceed to refresh helpers/insets to V3 empty-hide.
      } else if (r.includes("// ZAN_ARC_INSET_FRAME_V4:")) {
        r = replaceOnce(
          r,
          "// ZAN_ARC_INSET_FRAME_V4:",
          "// ZAN_ARC_INSET_FRAME_V5:",
          "multi_contents_view:upgrade_v4_to_v5_marker"
        );
      } else if (r.includes("// ZAN_ARC_INSET_FRAME_V3:")) {
        r = replaceOnce(
          r,
          "// ZAN_ARC_INSET_FRAME_V3:",
          "// ZAN_ARC_INSET_FRAME_V5:",
          "multi_contents_view:upgrade_v3_to_v5_marker"
        );
      } else if (r.includes("// ZAN_ARC_INSET_FRAME_V2:")) {
        r = replaceOnce(
          r,
          "// ZAN_ARC_INSET_FRAME_V2:",
          "// ZAN_ARC_INSET_FRAME_V5:",
          "multi_contents_view:upgrade_v2_to_v5_marker"
        );
      } else {
        r = replaceOnce(
          r,
          "// ZAN_ARC_INSET_FRAME_V1:",
          "// ZAN_ARC_INSET_FRAME_V5:",
          "multi_contents_view:upgrade_v1_to_v5_marker"
        );
      }

      const v2Includes = '#include <map>\n#include <utility>\n#include "base/functional/bind.h"\n#include "base/no_destructor.h"\n#include "ui/compositor/layer.h"\n#include "ui/compositor/layer_solid_color.h"';
      const v3Includes = '#include <array>\n#include <cstdint>\n#include <map>\n#include <memory>\n#include <optional>\n#include <set>\n#include <utility>\n#include "base/functional/bind.h"\n#include "base/functional/callback.h"\n#include "base/memory/raw_ptr.h"\n#include "base/no_destructor.h"\n#include "build/build_config.h"\n#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"\n#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"\n#include "content/public/browser/web_contents_observer.h"\n#include "ui/compositor/layer.h"\n#include "ui/compositor/layer_solid_color.h"';
      if (r.includes(v2Includes)) {
        r = replaceOnce(r, v2Includes, v3Includes, "multi_contents_view:upgrade_v2_to_v4_includes");
      } else if (!r.includes('#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"')) {
        r = replaceOnce(r, '#include "ui/compositor/layer.h"', v3Includes, "multi_contents_view:v4_includes");
      }

      const v3HelperRe = /namespace \{\n#if defined\(USE_AURA\)[\s\S]*?\}  \/\/ namespace\n\nMultiContentsView::MultiContentsView\(/;
      const v2HelperRe = /namespace \{\nstd::map<MultiContentsView\*,[\s\S]*?\}  \/\/ namespace\n\nMultiContentsView::MultiContentsView\(/;
      if (v3HelperRe.test(r)) {
        r = r.replace(v3HelperRe, `${v4HelpersBlock}\n\nMultiContentsView::MultiContentsView(`);
      } else if (v2HelperRe.test(r)) {
        r = r.replace(v2HelperRe, `${v4HelpersBlock}\n\nMultiContentsView::MultiContentsView(`);
      } else if (!r.includes("ZanMcvStates()")) {
        r = replaceOnce(
          r,
          "MultiContentsView::MultiContentsView(",
          `${v4HelpersBlock}\n\nMultiContentsView::MultiContentsView(`,
          "multi_contents_view:v4_helper_fn"
        );
      }

      const v2CtorSub = `  background_view_ =
      AddChildView(std::make_unique<MultiContentsBackgroundView>(browser_view));
  if (zan::IsShellEnabled() && browser_view_) {
    const BrowserWindowInterface* b = browser_view_->browser();
    const uint64_t token = zan::RegisterFrameColorChangedCallback(
        b, base::BindRepeating(
               [](MultiContentsView* self) {
                 ApplyZanFrameColorToBackground(self->background_view_,
                                                self->browser_view_);
               },
               base::Unretained(this)));
    ZanMcvFrameColorSubs()[this] = {b, token};
    ApplyZanFrameColorToBackground(background_view_, browser_view_);
  }`;
      const v3CtorSub = `  background_view_ =
      AddChildView(std::make_unique<MultiContentsBackgroundView>(browser_view));
  if (zan::IsShellEnabled() && browser_view_) {
    auto state = std::make_unique<ZanMcvState>();
    state->browser = browser_view_->browser();
    auto sync_cb = base::BindRepeating(
        [](MultiContentsView* self) {
          SyncZanInsetFrameVisuals(
              self, self->background_view_, self->browser_view_,
              self->contents_container_views_, self->IsInSplitView(),
              MultiContentsView::kSplitViewContentRoundedCorners,
              self->GetBackgroundRadii(), self->GetActiveContentsView(),
              /*allow_invalidate_layout=*/true);
        },
        base::Unretained(this));
    state->frame_color_token =
        zan::RegisterFrameColorChangedCallback(state->browser, sync_cb);
    auto ready_cb = base::BindRepeating(
        [](MultiContentsView* self) {
          SyncZanInsetFrameVisuals(
              self, self->background_view_, self->browser_view_,
              self->contents_container_views_, self->IsInSplitView(),
              MultiContentsView::kSplitViewContentRoundedCorners,
              self->GetBackgroundRadii(), self->GetActiveContentsView(),
              /*allow_invalidate_layout=*/true,
              /*sync_observers=*/false);
        },
        base::Unretained(this));
    for (auto& obs : state->wc_observers) {
      obs = std::make_unique<ZanBackdropWebContentsObserver>(ready_cb);
    }
    ZanMcvStates()[this] = std::move(state);
    ApplyZanFrameColorToBackground(background_view_, browser_view_);
  }`;
      if (r.includes(v2CtorSub)) {
        r = replaceOnce(r, v2CtorSub, v3CtorSub, "multi_contents_view:upgrade_v2_to_v3_ctor");
      } else if (!r.includes("ZanMcvStates()[this]")) {
        r = replaceOnce(
          r,
          "  background_view_ =\n      AddChildView(std::make_unique<MultiContentsBackgroundView>(browser_view));",
          v3CtorSub,
          "multi_contents_view:v3_ctor_sub"
        );
      }

      const v3AttachMasks = `  if constexpr (kZanUseAuraCornerMask) {
    if (ZanMcvState* zan_state = GetZanMcvState(this)) {
      zan_state->corner_masks = std::make_unique<zan::ZanInsetCornerMasks>();
      zan_state->corner_masks->AttachToHost(this);
    }
  }
  lens_overlay_view_ = AddChildView(std::move(lens_overlay_view));`;
      const v4AttachMasks = `  if (ZanMcvState* zan_state = GetZanMcvState(this)) {
    zan_state->empty_canvas =
        AddChildView(std::make_unique<zan::ZanEmptyCanvasView>());
    if constexpr (kZanUseAuraCornerMask) {
      zan_state->corner_masks = std::make_unique<zan::ZanInsetCornerMasks>();
      zan_state->corner_masks->AttachToHost(this);
      zan_state->corner_masks->SetEmptyCanvasView(zan_state->empty_canvas);
    }
  }
  lens_overlay_view_ = AddChildView(std::move(lens_overlay_view));`;
      if (r.includes(v3AttachMasks)) {
        r = replaceOnce(
          r,
          v3AttachMasks,
          v4AttachMasks,
          "multi_contents_view:upgrade_v3_to_v4_attach_empty_canvas"
        );
      } else if (!r.includes("SetEmptyCanvasView(")) {
        r = replaceOnce(
          r,
          "  lens_overlay_view_ = AddChildView(std::move(lens_overlay_view));",
          v4AttachMasks,
          "multi_contents_view:v4_attach_empty_canvas_and_masks"
        );
      }

      if (r.includes("UnregisterZanMcvFrameColorSub(this);")) {
        r = replaceOnce(
          r,
          "UnregisterZanMcvFrameColorSub(this);",
          "DestroyZanMcvState(this);",
          "multi_contents_view:upgrade_v2_to_v3_dtor"
        );
      } else if (!r.includes("DestroyZanMcvState(this);")) {
        r = replaceOnce(
          r,
          "MultiContentsView::~MultiContentsView() {",
          `MultiContentsView::~MultiContentsView() {
  DestroyZanMcvState(this);`,
          "multi_contents_view:v3_dtor_erase"
        );
      }

      const v2Theme = `void MultiContentsView::OnThemeChanged() {
  views::View::OnThemeChanged();
  ApplyZanFrameColorToBackground(background_view_, browser_view_);
  UpdateContentsBorderAndOverlay();`;
      const v3Theme = `void MultiContentsView::OnThemeChanged() {
  views::View::OnThemeChanged();
  // View::PropagateThemeChanged notifies children before parents, so
  // ContentsWebView::OnThemeChanged has already run by this point.
  SyncZanInsetFrameVisuals(this, background_view_, browser_view_,
                           contents_container_views_, IsInSplitView(),
                           MultiContentsView::kSplitViewContentRoundedCorners,
                           GetBackgroundRadii(), GetActiveContentsView(),
                           /*allow_invalidate_layout=*/true);
  UpdateContentsBorderAndOverlay();`;
      if (r.includes(v2Theme)) {
        r = replaceOnce(r, v2Theme, v3Theme, "multi_contents_view:upgrade_v2_to_v3_theme");
      } else if (!r.includes("View::PropagateThemeChanged notifies children before parents")) {
        r = replaceOnce(
          r,
          `void MultiContentsView::OnThemeChanged() {
  views::View::OnThemeChanged();
  UpdateContentsBorderAndOverlay();`,
          v3Theme,
          "multi_contents_view:v3_on_theme_changed"
        );
      }

      const origGetRadii = `const gfx::RoundedCornersF& MultiContentsView::GetBackgroundRadii() const {
  return background_view_->GetRoundedCorners();
}`;
      const v4GetRadii = `const gfx::RoundedCornersF& MultiContentsView::GetBackgroundRadii() const {
  if (const ZanMcvState* zan_state = GetZanMcvState(this)) {
    return zan_state->requested_bg_radii;
  }
  return background_view_->GetRoundedCorners();
}`;
      if (r.includes(origGetRadii)) {
        r = replaceOnce(r, origGetRadii, v4GetRadii, "multi_contents_view:v4_get_background_radii");
      }

      const v1RadiiFn = `void MultiContentsView::SetBackgroundRadii(const gfx::RoundedCornersF& radii) {
  if (radii == GetBackgroundRadii()) {
    return;
  }

  background_view_->SetRoundedCorners(radii);

  if (!IsInSplitView()) {
    const bool zan_inset =
        zan::IsShellEnabled() && browser_view_ &&
        browser_view_->GetIsNormalType() && !browser_view_->IsFullscreen();
    GetActiveContentsContainerView()->SetRoundedCorners(
        zan_inset ? gfx::RoundedCornersF(10.0f) : radii);
    GetInactiveContentsContainerView()->SetRoundedCorners(
        gfx::RoundedCornersF());
  }
}`;
      const v3RadiiFn = `void MultiContentsView::SetBackgroundRadii(const gfx::RoundedCornersF& radii) {
  if (radii == GetBackgroundRadii()) {
    return;
  }

  background_view_->SetRoundedCorners(radii);

  if (!IsInSplitView()) {
    GetActiveContentsContainerView()->SetRoundedCorners(
        ComputeZanClipCorners(
            browser_view_, background_view_, /*is_in_split=*/false,
            /*is_active=*/true,
            MultiContentsView::kSplitViewContentRoundedCorners, radii));
    GetInactiveContentsContainerView()->SetRoundedCorners(
        gfx::RoundedCornersF());
  }
}`;
      const v4RadiiFn = `void MultiContentsView::SetBackgroundRadii(const gfx::RoundedCornersF& radii) {
  const bool zan_inset = IsZanInsetActive(browser_view_);
  const gfx::RoundedCornersF desired_bg_radii =
      zan_inset ? gfx::RoundedCornersF() : radii;
  if (ZanMcvState* zan_state = GetZanMcvState(this)) {
    if (radii == zan_state->requested_bg_radii &&
        background_view_->GetRoundedCorners() == desired_bg_radii) {
      return;
    }
    zan_state->requested_bg_radii = radii;
  } else if (radii == GetBackgroundRadii()) {
    return;
  }

  background_view_->SetRoundedCorners(desired_bg_radii);

  if (!IsInSplitView()) {
    GetActiveContentsContainerView()->SetRoundedCorners(
        ComputeZanClipCorners(
            browser_view_, background_view_, /*is_in_split=*/false,
            /*is_active=*/true,
            MultiContentsView::kSplitViewContentRoundedCorners, radii));
    GetInactiveContentsContainerView()->SetRoundedCorners(
        gfx::RoundedCornersF());
  }
}`;
      if (r.includes(v3RadiiFn)) {
        r = replaceOnce(r, v3RadiiFn, v4RadiiFn, "multi_contents_view:upgrade_v3_to_v4_set_background_radii");
      } else if (r.includes(v1RadiiFn)) {
        r = replaceOnce(r, v1RadiiFn, v4RadiiFn, "multi_contents_view:upgrade_v1_to_v4_set_background_radii");
      }

      const v3LayoutMasks = `  if (ZanMcvState* zan_state = GetZanMcvState(this);
      zan_state && zan_state->corner_masks &&
      contents_container_views_.size() >= 2) {
    const bool is_in_split = IsInSplitView();
    const bool use_mask =
        ShouldUseZanCornerMask(browser_view_, background_view_, is_in_split);
    const ContentsContainerView* active_container =
        GetActiveContentsContainerView();
    const bool is_slot0 =
        active_container == contents_container_views_[0].get();
    const gfx::Rect& active_rect = is_slot0 ? start_rect : end_rect;
    const bool active_visible =
        active_container && active_container->GetVisible();
    zan_state->corner_masks->PopulateChildLayouts(
        gfx::Rect(width, height), use_mask, zan::kZanInsetCornerRadius,
        active_visible, active_rect, &layouts.child_layouts);
  }
  layouts.child_layouts.emplace_back(lens_overlay_view_.get(),
                                     lens_overlay_view_->GetVisible(),
                                     gfx::Rect(width, height));`;
      const v4LayoutMasks = `  if (ZanMcvState* zan_state = GetZanMcvState(this);
      zan_state && contents_container_views_.size() >= 2) {
    const bool is_in_split = IsInSplitView();
    const ContentsContainerView* active_container =
        GetActiveContentsContainerView();
    const bool is_slot0 =
        active_container == contents_container_views_[0].get();
    const gfx::Rect& active_rect = is_slot0 ? start_rect : end_rect;
    const bool active_visible =
        active_container && active_container->GetVisible();
    const bool use_mask =
        ShouldUseZanCornerMask(browser_view_, background_view_, is_in_split);
    if (zan_state->empty_canvas) {
      const ContentsWebView* active_cw = GetActiveContentsView();
      const content::WebContents* active_wc =
          active_cw ? active_cw->web_contents() : nullptr;
      const bool host_hidden_by_route_d =
          browser_view_ &&
          zan::IsHostContentHiddenByRouteD(browser_view_->browser());
      const bool show_empty_canvas =
          active_visible &&
          zan::ShouldShowEmptyCanvasCard(zan::EmptyCanvasCardInput{
              .shell_enabled = zan::IsShellEnabled(),
              .is_normal_type =
                  browser_view_ && browser_view_->GetIsNormalType(),
              .is_fullscreen = IsZanBrowserFullscreen(browser_view_),
              .is_in_split = is_in_split,
              .host_hidden_by_route_d = host_hidden_by_route_d,
              .active_is_placeholder = zan::IsEmptyPlaceholderTab(active_wc),
          });
      const zan::EmptyCanvasLayoutSpec ec_layout =
          zan::ComputeEmptyCanvasLayout(
              zan::InsetRect{0, 0, width, height},
              zan::InsetRect{active_rect.x(), active_rect.y(),
                             active_rect.width(), active_rect.height()},
              use_mask);
      layouts.child_layouts.emplace_back(
          zan_state->empty_canvas.get(), show_empty_canvas,
          gfx::Rect(ec_layout.view_bounds.x, ec_layout.view_bounds.y,
                    ec_layout.view_bounds.w, ec_layout.view_bounds.h));
    }
    if (zan_state->corner_masks) {
      zan_state->corner_masks->PopulateChildLayouts(
          gfx::Rect(width, height), use_mask, zan::kZanInsetCornerRadius,
          active_visible, active_rect, &layouts.child_layouts);
    }
  }
  layouts.child_layouts.emplace_back(lens_overlay_view_.get(),
                                     lens_overlay_view_->GetVisible(),
                                     gfx::Rect(width, height));`;
      if (r.includes(v3LayoutMasks)) {
        r = replaceOnce(
          r,
          v3LayoutMasks,
          v4LayoutMasks,
          "multi_contents_view:upgrade_v3_to_v4_layout_empty_canvas"
        );
      } else if (!r.includes("zan_state->empty_canvas.get()")) {
        r = replaceOnce(
          r,
          `  layouts.child_layouts.emplace_back(lens_overlay_view_.get(),
                                     lens_overlay_view_->GetVisible(),
                                     gfx::Rect(width, height));`,
          v4LayoutMasks,
          "multi_contents_view:v4_layout_empty_canvas_and_masks"
        );
      }

      const beforeLayoutM160Prefix = `void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
  UpdateTopSeparatorLayer(layout);

`;
      const beforeLayoutM159Prefix = `void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
`;
      const beforeLayoutPrefix = r.includes(beforeLayoutM160Prefix)
        ? beforeLayoutM160Prefix
        : beforeLayoutM159Prefix;
      const v2BeforeLayout = `${beforeLayoutPrefix}  if (zan::IsShellEnabled() && browser_view_ &&
      browser_view_->GetIsNormalType()) {
    const bool is_in_split = IsInSplitView();
    const bool zan_inset = !browser_view_->IsFullscreen();
    constexpr gfx::RoundedCornersF kZanInsetCorners{10.0f};
    for (auto& contents_container_view : contents_container_views_) {
      const bool is_active =
          contents_container_view->contents_view() == GetActiveContentsView();
      contents_container_view->SetRoundedCorners(
          is_in_split
              ? (zan_inset ? kZanInsetCorners : kSplitViewContentRoundedCorners)
              : (is_active ? (zan_inset ? kZanInsetCorners : GetBackgroundRadii())
                           : gfx::RoundedCornersF()));
    }
  }
  ApplyZanFrameColorToBackground(background_view_, browser_view_);
  if (!target_content_bounds_) {`;
      const v1BeforeLayout = `${beforeLayoutPrefix}  if (zan::IsShellEnabled() && browser_view_ &&
      browser_view_->GetIsNormalType()) {
    const bool is_in_split = IsInSplitView();
    const bool zan_inset = !browser_view_->IsFullscreen();
    constexpr gfx::RoundedCornersF kZanInsetCorners{10.0f};
    for (auto& contents_container_view : contents_container_views_) {
      const bool is_active =
          contents_container_view->contents_view() == GetActiveContentsView();
      contents_container_view->SetRoundedCorners(
          is_in_split
              ? (zan_inset ? kZanInsetCorners : kSplitViewContentRoundedCorners)
              : (is_active ? (zan_inset ? kZanInsetCorners : GetBackgroundRadii())
                           : gfx::RoundedCornersF()));
    }
  }
  if (!target_content_bounds_) {`;
      const v3BeforeLayout = `${beforeLayoutPrefix}  const bool is_in_split = IsInSplitView();
  SyncZanInsetFrameVisuals(this, background_view_, browser_view_,
                           contents_container_views_, is_in_split,
                           MultiContentsView::kSplitViewContentRoundedCorners,
                           GetBackgroundRadii(), GetActiveContentsView(),
                           /*allow_invalidate_layout=*/false);
  if (zan::IsShellEnabled() && browser_view_ &&
      browser_view_->GetIsNormalType()) {
    for (auto& contents_container_view : contents_container_views_) {
      const bool is_active =
          contents_container_view->contents_view() == GetActiveContentsView();
      contents_container_view->SetRoundedCorners(ComputeZanClipCorners(
          browser_view_, background_view_, is_in_split, is_active,
          MultiContentsView::kSplitViewContentRoundedCorners,
          GetBackgroundRadii()));
    }
  }
  if (ZanMcvState* zan_state = GetZanMcvState(this)) {
    if (zan_state->empty_canvas) {
      const auto* active_cl =
          layout.GetLayoutFor(GetActiveContentsContainerView());
      const auto* ec_cl = layout.GetLayoutFor(zan_state->empty_canvas.get());
      if (active_cl && ec_cl && ec_cl->visible) {
        zan_state->empty_canvas->SetCardRectInView(zan::InsetRect{
            active_cl->bounds.x() - ec_cl->bounds.x(),
            active_cl->bounds.y() - ec_cl->bounds.y(),
            active_cl->bounds.width(),
            active_cl->bounds.height(),
        });
      }
    }
    if (zan_state->corner_masks) {
      const bool use_mask =
          ShouldUseZanCornerMask(browser_view_, background_view_, is_in_split);
      const SkColor frame_color =
          PeekZanSolidFrameColor(background_view_, browser_view_)
              .value_or(SK_ColorTRANSPARENT);
      zan_state->corner_masks->SyncFromAppliedLayout(
          layout, GetActiveContentsContainerView(), use_mask,
          zan::kZanInsetCornerRadius, frame_color);
    }
  }
  if (!target_content_bounds_) {`;
      if (r.includes(v2BeforeLayout)) {
        r = replaceOnce(r, v2BeforeLayout, v3BeforeLayout, "multi_contents_view:upgrade_v2_to_v3_before_layout");
      } else if (r.includes(v1BeforeLayout)) {
        r = replaceOnce(r, v1BeforeLayout, v3BeforeLayout, "multi_contents_view:upgrade_v1_to_v3_before_layout");
      }

      const v1UpdateBorder = `void MultiContentsView::UpdateContentsBorderAndOverlay() {
  const bool is_in_split = IsInSplitView();
  const bool zan_inset =
      zan::IsShellEnabled() && browser_view_ &&
      browser_view_->GetIsNormalType() && !browser_view_->IsFullscreen();
  constexpr gfx::RoundedCornersF kZanInsetCorners{10.0f};
  for (auto& contents_container_view : contents_container_views_) {
    const bool is_active =
        contents_container_view->contents_view() == GetActiveContentsView();
    contents_container_view->SetRoundedCorners(
        is_in_split
            ? (zan_inset ? kZanInsetCorners : kSplitViewContentRoundedCorners)
            : (is_active ? (zan_inset ? kZanInsetCorners : GetBackgroundRadii())
                         : gfx::RoundedCornersF()));
    contents_container_view->UpdateBorderAndOverlay(
        is_in_split, is_active, is_active && active_contents_view_highlighted_);
  }
}`;
      const v3UpdateBorder = `void MultiContentsView::UpdateContentsBorderAndOverlay() {
  const bool is_in_split = IsInSplitView();
  for (auto& contents_container_view : contents_container_views_) {
    const bool is_active =
        contents_container_view->contents_view() == GetActiveContentsView();
    contents_container_view->SetRoundedCorners(ComputeZanClipCorners(
        browser_view_, background_view_, is_in_split, is_active,
        MultiContentsView::kSplitViewContentRoundedCorners,
        GetBackgroundRadii()));
    contents_container_view->UpdateBorderAndOverlay(
        is_in_split, is_active, is_active && active_contents_view_highlighted_);
  }
  SyncZanInsetFrameVisuals(this, background_view_, browser_view_,
                           contents_container_views_, is_in_split,
                           MultiContentsView::kSplitViewContentRoundedCorners,
                           GetBackgroundRadii(), GetActiveContentsView(),
                           /*allow_invalidate_layout=*/true);
}`;
      if (r.includes(v1UpdateBorder)) {
        r = replaceOnce(r, v1UpdateBorder, v3UpdateBorder, "multi_contents_view:upgrade_v3_update_corners");
      }

      const legacyLayoutInset = `  const bool zan_inset =
      zan::IsShellEnabled() && browser_view_ &&
      browser_view_->GetIsNormalType() && !browser_view_->IsFullscreen();`;
      if (r.includes(legacyLayoutInset)) {
        r = replaceOnce(
          r,
          legacyLayoutInset,
          "  const bool zan_inset = IsZanInsetActive(browser_view_);",
          "multi_contents_view:v5_safe_layout_inset"
        );
      }

      if (!r.includes("zan::kPageFrameInsetDip")) {
        r = replaceOnce(r, '#include "chrome/browser/ui/zan/zan_hooks.h"',
            '#include "chrome/browser/ui/zan/zan_frame_spacing.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"',
            "multi_contents_view:frame_spacing_header");
        r = replaceOnce(r, "? 6\n          : 0;", "? zan::kPageFrameInsetDip\n          : 0;",
            "multi_contents_view:frame_spacing_top");
        r = replaceOnce(r, "TLBR(zan_top_inset, 6, 6, 6)",
            "TLBR(zan_top_inset, zan::kPageFrameInsetDip,\n                                         zan::kPageFrameInsetDip, zan::kPageFrameInsetDip)",
            "multi_contents_view:frame_spacing_edges");
      }
      // The frame gap between a docked sidebar and the web card resizes the
      // sidebar and shows its handle; it sits above the corner pieces.
      if (!r.includes('#include "chrome/browser/ui/zan/zan_sidebar_resize_grip.h"')) {
        r = replaceOnce(r, '#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"',
            '#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"\n#include "chrome/browser/ui/zan/zan_sidebar_resize_grip.h"',
            "multi_contents_view:resize_gap_header");
      }
      if (!r.includes("zan_state->sidebar_resize_gap =")) {
        r = replaceOnce(r, "  lens_overlay_view_ = AddChildView(std::move(lens_overlay_view));",
            `  if (ZanMcvState* zan_state = GetZanMcvState(this)) {
    zan_state->sidebar_resize_gap =
        AddChildView(std::make_unique<zan::SidebarResizeGrip>(
            zan::SidebarResizeGrip::Role::kGap,
            base::BindRepeating(
                [](MultiContentsView* self) {
                  return PeekZanSolidFrameColor(self->background_view_,
                                                self->browser_view_);
                },
                base::Unretained(this))));
  }
  lens_overlay_view_ = AddChildView(std::move(lens_overlay_view));`,
            "multi_contents_view:resize_gap_view");
      }
      if (!r.includes("zan_state->sidebar_resize_gap.get()")) {
        r = replaceOnce(r, "  layouts.child_layouts.emplace_back(lens_overlay_view_.get(),",
            `  if (ZanMcvState* zan_state = GetZanMcvState(this);
      zan_state && zan_state->sidebar_resize_gap) {
    const int gap =
        IsInSplitView() ? split_view_insets_.left() : zan::kPageFrameInsetDip;
    layouts.child_layouts.emplace_back(
        zan_state->sidebar_resize_gap.get(), zan_inset && gap > 0,
        gfx::Rect(start_rect.x() - gap, start_rect.y(), gap,
                  available_space.height()));
  }
  layouts.child_layouts.emplace_back(lens_overlay_view_.get(),`,
            "multi_contents_view:resize_gap_layout");
      }
      return r;
    };

    if (src.includes("ZAN_ARC_INSET_FRAME_V5") || src.includes("ZAN_ARC_INSET_FRAME_V4") || src.includes("ZAN_ARC_INSET_FRAME_V3") || src.includes("ZAN_ARC_INSET_FRAME_V2") || src.includes("ZAN_ARC_INSET_FRAME_V1")) {
      return applyToV5(src);
    }

    let out = replaceOnce(
      src,
      '#include "chrome/browser/ui/views/frame/browser_view.h"',
      '#include "chrome/browser/ui/views/frame/browser_view.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "chrome/browser/ui/zan/zan_switches.h"',
      "multi_contents_view:includes"
    );
    out = replaceOnce(
      out,
      `  if (!IsInSplitView()) {
    GetActiveContentsContainerView()->SetRoundedCorners(radii);
    GetInactiveContentsContainerView()->SetRoundedCorners(
        gfx::RoundedCornersF());
  }`,
      `  if (!IsInSplitView()) {
    const bool zan_inset =
        zan::IsShellEnabled() && browser_view_ &&
        browser_view_->GetIsNormalType() && !browser_view_->IsFullscreen();
    GetActiveContentsContainerView()->SetRoundedCorners(
        zan_inset ? gfx::RoundedCornersF(10.0f) : radii);
    GetInactiveContentsContainerView()->SetRoundedCorners(
        gfx::RoundedCornersF());
  }`,
      "multi_contents_view:set_background_radii"
    );
    out = replaceOnce(
      out,
      `  const bool show_background =
      drop_target_view_->GetVisible() || IsInSplitView();
  layouts.child_layouts.emplace_back(background_view_.get(), show_background,
                                     available_space);

  if (IsDragAndDropEnabled()) {
    available_space =
        CalculateDropTargetLayout(available_space, layouts.child_layouts);
  }

  available_space =
      CalculateSeparatorLayouts(available_space, layouts.child_layouts);

  if (IsInSplitView()) {
    available_space.Inset(split_view_insets_);
  }`,
      `  // ZAN_ARC_INSET_FRAME_V1: Arc-style frame inset & rounded web contents
  // in normal non-fullscreen Zan windows (background color follows ThemeService
  // user color set on Space switch).
  const bool zan_inset =
      zan::IsShellEnabled() && browser_view_ &&
      browser_view_->GetIsNormalType() && !browser_view_->IsFullscreen();
  const bool show_background =
      drop_target_view_->GetVisible() || IsInSplitView() || zan_inset;
  layouts.child_layouts.emplace_back(background_view_.get(), show_background,
                                     available_space);

  if (IsDragAndDropEnabled()) {
    available_space =
        CalculateDropTargetLayout(available_space, layouts.child_layouts);
  }

  available_space =
      CalculateSeparatorLayouts(available_space, layouts.child_layouts);

  const int zan_top_inset =
      (zan_inset && zan::IsTopToolbarHiddenForBrowser(browser_view_->browser()))
          ? 6
          : 0;
  if (IsInSplitView()) {
    gfx::Insets effective_split = split_view_insets_;
    if (zan_top_inset > 0 && effective_split.top() < zan_top_inset) {
      effective_split.set_top(zan_top_inset);
    }
    available_space.Inset(effective_split);
  } else if (zan_inset) {
    available_space.Inset(gfx::Insets::TLBR(zan_top_inset, 6, 6, 6));
  }`,
      "multi_contents_view:arc_inset_layout"
    );
    const coldBeforeLayoutM160 = `void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
  UpdateTopSeparatorLayer(layout);

  if (!target_content_bounds_) {`;
    const coldBeforeLayoutM159 = `void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
  if (!target_content_bounds_) {`;
    const isM160BeforeLayout = out.includes(coldBeforeLayoutM160);
    const coldBeforeLayoutAnchor = isM160BeforeLayout
      ? coldBeforeLayoutM160
      : coldBeforeLayoutM159;
    const coldBeforeLayoutPrefix = isM160BeforeLayout
      ? `void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
  UpdateTopSeparatorLayer(layout);

`
      : `void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
`;
    out = replaceOnce(
      out,
      coldBeforeLayoutAnchor,
      `${coldBeforeLayoutPrefix}  if (zan::IsShellEnabled() && browser_view_ &&
      browser_view_->GetIsNormalType()) {
    const bool is_in_split = IsInSplitView();
    const bool zan_inset = !browser_view_->IsFullscreen();
    constexpr gfx::RoundedCornersF kZanInsetCorners{10.0f};
    for (auto& contents_container_view : contents_container_views_) {
      const bool is_active =
          contents_container_view->contents_view() == GetActiveContentsView();
      contents_container_view->SetRoundedCorners(
          is_in_split
              ? (zan_inset ? kZanInsetCorners : kSplitViewContentRoundedCorners)
              : (is_active ? (zan_inset ? kZanInsetCorners : GetBackgroundRadii())
                           : gfx::RoundedCornersF()));
    }
  }
  if (!target_content_bounds_) {`,
      "multi_contents_view:before_apply_layout_corners"
    );
    out = replaceOnce(
      out,
      `void MultiContentsView::UpdateContentsBorderAndOverlay() {
  const bool is_in_split = IsInSplitView();
  for (auto& contents_container_view : contents_container_views_) {
    const bool is_active =
        contents_container_view->contents_view() == GetActiveContentsView();
    contents_container_view->SetRoundedCorners(
        is_in_split
            ? kSplitViewContentRoundedCorners
            : (is_active ? GetBackgroundRadii() : gfx::RoundedCornersF()));
    contents_container_view->UpdateBorderAndOverlay(
        is_in_split, is_active, is_active && active_contents_view_highlighted_);
  }
}`,
      `void MultiContentsView::UpdateContentsBorderAndOverlay() {
  const bool is_in_split = IsInSplitView();
  const bool zan_inset =
      zan::IsShellEnabled() && browser_view_ &&
      browser_view_->GetIsNormalType() && !browser_view_->IsFullscreen();
  constexpr gfx::RoundedCornersF kZanInsetCorners{10.0f};
  for (auto& contents_container_view : contents_container_views_) {
    const bool is_active =
        contents_container_view->contents_view() == GetActiveContentsView();
    contents_container_view->SetRoundedCorners(
        is_in_split
            ? (zan_inset ? kZanInsetCorners : kSplitViewContentRoundedCorners)
            : (is_active ? (zan_inset ? kZanInsetCorners : GetBackgroundRadii())
                         : gfx::RoundedCornersF()));
    contents_container_view->UpdateBorderAndOverlay(
        is_in_split, is_active, is_active && active_contents_view_highlighted_);
  }
}`,
      "multi_contents_view:update_corners"
    );
    return applyToV5(out);
  }
);

// Align M159's kClipAndSingleReflow unclipped_contents_region with Zan's 0-DIP
// collapsed VerticalTabStrip width and fractional-DPI content overlap BEFORE
// SidePanel/shadow_box insets and BEFORE contents_layout.bounds.Intersect().
// VerticalTabStripRegionView::GetMinimumSize().width() returns 0 in Zan shell
// mode and 56 in --disable-zan-shell mode. Windows uses the same trailing
// corner geometry for the hover shadow and the child window.
patchFile(
  "chrome/browser/ui/views/frame/layout/browser_view_tabbed_layout_impl.cc",
  "ZAN_VTS_ZERO_DIP_SINGLE_REFLOW_V2",
  (src) => {
    let out = replaceOnce(
      src,
      "#include <algorithm>",
      "#include <algorithm>\n#include <array>",
      "tabbed_layout:include_array"
    );
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/views/frame/shadow_frame_view.h"',
      '#include "chrome/browser/ui/views/frame/shadow_frame_view.h"\n#include "chrome/browser/ui/zan/zan_frame_spacing.h"\n#include "chrome/browser/ui/zan/zan_fullscreen_sidebar.h"\n#include "chrome/browser/ui/zan/zan_switches.h"',
      "tabbed_layout:flyout_shadow_includes"
    );
    out = replaceOnce(out,
        "  layout_data_->tab_strip_type = delegate().GetTabStripType();",
        `  layout_data_->tab_strip_type = delegate().GetTabStripType();
  if (auto* region = views().vertical_tab_strip_region_view.get();
      region && region->GetViewByID(zan::kZanShellViewId)) {
    auto fullscreen_mode = zan::SidebarWindowMode::kWindowed;
    if (is_fullscreen(layout_data_->window_state)) {
      fullscreen_mode = layout_data_->tab_strip_type == TabStripType::kVertical
                            ? zan::SidebarWindowMode::kBrowserFullscreen
                            : zan::SidebarWindowMode::kHiddenFullscreen;
    }
    zan::SyncFullscreenSidebar(region, fullscreen_mode);
  }`, "tabbed_layout:reset_hover_on_mode_change");
    out = replaceOnce(out,
        "    preferred_vertical_tab_strip_width =\n        vertical_tab_strip->GetPreferredSize().width();",
        `    const bool fullscreen_flyout =
        is_fullscreen(layout_data_->window_state) &&
        views().vertical_tab_strip_region_view->GetViewByID(zan::kZanShellViewId);
    preferred_vertical_tab_strip_width =
        fully_expanded ? vertical_tab_strip->uncollapsed_width() :
        fullscreen_flyout ? 0 : vertical_tab_strip->GetPreferredSize().width();`,
        "tabbed_layout:fullscreen_zero_rail");
    out = replaceOnce(out,
        "    layout.vertical_tab_strip_collapsed_state =\n        GetVerticalTabStripCollapsedState();",
        `    layout.vertical_tab_strip_collapsed_state =
        fully_expanded ? VerticalTabStripCollapsedState::kExpanded :
        fullscreen_flyout ? VerticalTabStripCollapsedState::kCollapsed
                          : GetVerticalTabStripCollapsedState();`,
        "tabbed_layout:fullscreen_transient_collapse");
    out = replaceOnce(out,
        "    views().vertical_tab_strip_region_view->SetToolbarHeightForLayout(",
        `    auto* region = views().vertical_tab_strip_region_view.get();
    if (region->parent() == views().browser_view &&
        region->GetWidget() && region->GetViewByID(zan::kZanShellViewId) &&
        (region->is_expanded_on_hover() ||
         layout_data_->vertical_tab_strip_animation.current_motion ==
             TabStripAnimations::kCollapseOnHover)) {
      // Proposed bounds of the actual window, expressed in logical BrowserView
      // coordinates. Panels and inspected WebContents do not enter this layout.
      auto* browser_view = views().browser_view.get();
      auto* root = browser_view->GetWidget()->GetRootView();
      const gfx::Rect client = browser_view->GetMirroredRect(
          views::View::ConvertRectToTarget(root, browser_view, root->GetLocalBounds()));
      int top = client.y();
      if (delegate().IsToolbarVisible() && toolbar_bounds) {
        int bar_bottom = toolbar_bounds->bottom();
        if (delegate().IsBookmarkBarVisible()) {
          if (auto bookmarks = layout.GetBoundsFor(views().bookmark_bar, browser_view)) {
            bar_bottom = std::max(bar_bottom, bookmarks->bottom());
          }
        }
        // The child adds half the separation. Its visible top is bar_bottom
        // minus half the separation and its visible bottom is client.bottom()-4.
        const int inset = zan::FlyoutWindowInset(region->GetWidget()->IsFullscreen(), false);
        top = std::max(top, bar_bottom - 2 * inset);
      }
      auto& bounds = layout.children.at(region).bounds;
      bounds = gfx::Rect(client.x(), top, bounds.width(),
                         std::max(0, client.bottom() - top));
    }
    views().vertical_tab_strip_region_view->SetToolbarHeightForLayout(`,
        "tabbed_layout:window_relative_flyout");
    out = replaceOnce(out,
        "  views().multi_contents_view->SetShouldShowTopSeparator(\n      separator_info.multi_contents_separator);",
        `  const bool page_frame_owns_top_edge =
      (layout_data_->window_state == WindowState::kNormal ||
       layout_data_->window_state == WindowState::kMaximized) &&
      layout_data_->tab_strip_type == TabStripType::kVertical &&
      views().vertical_tab_strip_region_view->GetViewByID(zan::kZanShellViewId) &&
      !delegate().IsToolbarVisible() && !delegate().IsBookmarkBarVisible() &&
      !horizontal_layout.has_side_panel() && !horizontal_layout.is_split_view &&
      !infobar_visible;
  views().multi_contents_view->SetShouldShowTopSeparator(
      separator_info.multi_contents_separator && !page_frame_owns_top_edge);`,
        "tabbed_layout:hidden_toolbar_page_separator");
    out = replaceOnce(out,
        "      params.InsetHorizontal(inset_amount, /*leading=*/true);",
        `      const bool no_rail = horizontal_layout.vertical_tab_strip_width == 0 &&
          views().vertical_tab_strip_region_view->GetViewByID(zan::kZanShellViewId);
      params.InsetHorizontal(no_rail ? 0 : inset_amount, /*leading=*/true);`,
        "tabbed_layout:no_hidden_rail_overlap");
    out = replaceOnce(out, "  int vertical_tab_strip_width = 0;",
      "  int vertical_tab_strip_width = 0;\n  int zan_expanded_width = 0;", "tabbed_layout:frame_allocation");
    out = replaceOnce(out, "CalculateHorizontalLayout(\n    BrowserLayoutParams& params) const {",
      "CalculateHorizontalLayout(\n    BrowserLayoutParams& params, bool fully_expanded) const {",
      "tabbed_layout:expanded_allocation");
    out = replaceOnce(out, "            vertical_tab_strip->GetMinimumSize().width(),",
      "            fully_expanded ? tabs::kVerticalTabStripUncollapsedMinWidth : vertical_tab_strip->GetMinimumSize().width(),",
      "tabbed_layout:allocation_minimum");
    const allocation = "  layout_data_->horizontal_layout =\n      CalculateHorizontalLayout(layout_data_->revised_params);";
    out = replaceOnce(out, allocation, allocation + `
  if (zan::IsShellEnabled() && layout_data_->tab_strip_type == TabStripType::kVertical) {
    auto& actual = layout_data_->horizontal_layout;
    if (actual.vertical_tab_strip_collapsed_state == VerticalTabStripCollapsedState::kExpanded) {
      actual.zan_expanded_width = actual.vertical_tab_strip_width;
    } else {
      auto expanded_params = params;
      actual.zan_expanded_width = CalculateHorizontalLayout(expanded_params, true).vertical_tab_strip_width;
    }
  }`, "tabbed_layout:share_expanded_allocation");
    const post = "void BrowserViewTabbedLayoutImpl::DoPostLayoutVisualAdjustments(\n    const BrowserLayoutParams& params) {";
    out = replaceOnce(out, post, post + `
  if (zan::IsShellEnabled() && layout_data_->tab_strip_type == TabStripType::kVertical &&
      IsParentedTo(views().vertical_tab_strip_region_view, views().browser_view)) {
    views().vertical_tab_strip_region_view->LayoutZanSidebar(layout_data_->horizontal_layout.zan_expanded_width);
  }`, "tabbed_layout:position_allocated_sidebar");
    out = replaceOnce(
      out,
      "      shadow_frame->SetShadowCornerRadius(vertical_tabs_bottom_corner_size);",
      `#if BUILDFLAG(IS_WIN)
      // ZanShellView sets both radii after this frame's layout has resolved.
      if (!views().vertical_tab_strip_region_view->GetViewByID(zan::kZanShellViewId))
#endif
      {
        shadow_frame->SetShadowCornerRadius(vertical_tabs_bottom_corner_size);
      }`,
      "tabbed_layout:flyout_shadow_radii"
    );
    out = replaceOnce(
      out,
      "namespace {\n\n// Minimum area next to caption buttons",
      `struct ZanFlyoutCurveState {
  int last_motion = 0;  // 0=settled, 1=expand, 2=collapse
  double start_raw = 0.0;
  double start_factor = 0.0;
  double last_factor = 0.0;
};
DEFINE_UI_CLASS_PROPERTY_TYPE(ZanFlyoutCurveState*)
DEFINE_OWNED_UI_CLASS_PROPERTY_KEY(ZanFlyoutCurveState,
                                   kZanFlyoutCurveStateKey)

namespace {

// Minimum area next to caption buttons`,
      "tabbed_layout:zen_curve_property_key"
    );
    out = replaceOnce(
      out,
      "constexpr double kVerticalTabStripOutlineFadeOnHover = 0.5;",
      `constexpr double kVerticalTabStripOutlineFadeOnHover = 0.5;

// ZAN_VTS_ZEN_CURVE_V2: C0-continuous Zen asymmetric flyout curve mapper
// (250ms damped-spring reveal with ~1.1% overshoot vs 150ms crisp CSS ease
// hide), anchored per-View via owned ui::ClassProperty so mid-flight reversals
// have 0.0 DIP discontinuity with zero memory leaks or extra BUILD.gn deps.
double InvertZanShortExpandTween(double eased) {
  if (eased <= 0.0) {
    return 0.0;
  }
  if (eased >= 1.0) {
    return 1.0;
  }
  double lo = 0.0;
  double hi = 1.0;
  for (int i = 0; i < 12; ++i) {
    const double mid = 0.5 * (lo + hi);
    if (gfx::Tween::CalculateValue(browser_animations::kShortExpandTween, mid) <
        eased) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  return 0.5 * (lo + hi);
}

double EvalZanZenRevealCurve(double t) {
  if (t <= 0.0) {
    return 0.0;
  }
  if (t >= 1.0) {
    return 1.0;
  }
  struct Key { double x; double y; double m; };
  static constexpr std::array<Key, 7> kKeys = {{
      {0.00, 0.0000, 1.35}, {0.10, 0.1890, 2.75}, {0.20, 0.4970, 2.85},
      {0.30, 0.7430, 1.95}, {0.50, 0.9710, 0.55}, {0.73, 1.0109, 0.00},
      {1.00, 1.0000, 0.00},
  }};
  for (size_t i = 0; i + 1 < kKeys.size(); ++i) {
    const Key& a = kKeys.at(i);
    const Key& b = kKeys.at(i + 1);
    if (t <= b.x) {
      const double h = b.x - a.x;
      const double u = (t - a.x) / h;
      const double u2 = u * u;
      const double u3 = u2 * u;
      return (2.0 * u3 - 3.0 * u2 + 1.0) * a.y +
             (u3 - 2.0 * u2 + u) * h * a.m +
             (-2.0 * u3 + 3.0 * u2) * b.y +
             (u3 - u2) * h * b.m;
    }
  }
  return 1.0;
}

double EvalZanZenHideEase(double t) {
  if (t <= 0.0) {
    return 0.0;
  }
  if (t >= 1.0) {
    return 1.0;
  }
  // CSS ease cubic-bezier(0.25, 0.1, 0.25, 1.0).
  double s = t;
  for (int i = 0; i < 6; ++i) {
    const double inv = 1.0 - s;
    const double x =
        3.0 * inv * inv * s * 0.25 + 3.0 * inv * s * s * 0.25 + s * s * s;
    const double dx = 3.0 * inv * inv * 0.25 + 3.0 * s * s * 0.75;
    if (dx < 1e-6 && dx > -1e-6) {
      break;
    }
    s = std::clamp(s - (x - t) / dx, 0.0, 1.0);
  }
  const double inv = 1.0 - s;
  return std::clamp(
      3.0 * inv * inv * s * 0.1 + 3.0 * inv * s * s * 1.0 + s * s * s, 0.0,
      1.0);
}

double ComputeZanHoverWidthFactor(double raw_hover_width,
                                  bool expanding,
                                  bool collapsing,
                                  ZanFlyoutCurveState* state,
                                  double pin_factor = -1.0) {
  const int motion = expanding ? 1 : (collapsing ? 2 : 0);
  if (motion == 0) {
    if (!state) {
      return raw_hover_width;
    }
    // A pin can end a hover motion part-way. The card then leaves from the
    // width that keeps its rows where they were last shown, not from the raw
    // value the curve had replaced.
    if (state->last_motion != 0) {
      state->last_motion = 0;
      state->start_raw = raw_hover_width;
      state->start_factor = pin_factor >= 0.0 ? pin_factor : state->last_factor;
    }
    double factor = raw_hover_width;
    if (raw_hover_width > 0.0 && raw_hover_width < 1.0 &&
        state->start_raw > 1e-6 && state->start_raw < 1.0) {
      factor = std::clamp(
          raw_hover_width * state->start_factor / state->start_raw, 0.0, 1.0);
    } else {
      state->start_raw = raw_hover_width;
      state->start_factor = raw_hover_width;
    }
    state->last_factor = factor;
    return factor;
  }
  if (state && state->last_motion != motion) {
    const int prev_motion = state->last_motion;
    state->last_motion = motion;
    if (prev_motion == 0) {
      state->start_raw = (motion == 1) ? 0.0 : 1.0;
      state->start_factor = state->start_raw;
    } else {
      state->start_raw = raw_hover_width;
      state->start_factor = state->last_factor;
    }
  }
  const double start_raw =
      state ? state->start_raw : ((motion == 1) ? 0.0 : 1.0);
  const double start_factor = state ? state->start_factor : start_raw;
  double factor = raw_hover_width;
  if (motion == 1) {
    const double denom = 1.0 - start_raw;
    const double p = denom > 1e-6
                         ? std::clamp((raw_hover_width - start_raw) / denom,
                                      0.0, 1.0)
                         : 1.0;
    factor = start_factor +
             (1.0 - start_factor) *
                 EvalZanZenRevealCurve(InvertZanShortExpandTween(p));
  } else {
    const double denom = start_raw;
    const double p = denom > 1e-6
                         ? std::clamp((start_raw - raw_hover_width) / denom,
                                      0.0, 1.0)
                         : 1.0;
    const double u = InvertZanShortExpandTween(p);
    const double elapsed_ms =
        u * static_cast<double>(browser_animations::kShortExpandHideMs);
    const double t_hide = std::clamp(elapsed_ms / 150.0, 0.0, 1.0);
    factor = start_factor * (1.0 - EvalZanZenHideEase(t_hide));
  }
  if (state) {
    state->last_factor = factor;
  }
  return factor;
}`,
      "tabbed_layout:zen_flyout_curve_helpers"
    );
    out = replaceOnce(
      out,
      `      const int vertical_tab_strip_hover_width =
          std::max(0, tabs::kVerticalTabStripDefaultUncollapsedWidth -
                          horizontal_layout.vertical_tab_strip_width) *
          vertical_tab_strip_animation.expand_on_hover_width;`,
      `      ZanFlyoutCurveState* zan_curve_state = nullptr;
      if (views().vertical_tab_strip_region_view->GetMinimumSize().width() ==
          0) {
        zan_curve_state = views().vertical_tab_strip_region_view->GetProperty(
            kZanFlyoutCurveStateKey);
        if (!zan_curve_state) {
          zan_curve_state = views().vertical_tab_strip_region_view->SetProperty(
              kZanFlyoutCurveStateKey,
              std::make_unique<ZanFlyoutCurveState>());
        }
      }
      const int zan_target_width = zan::IsShellEnabled()
          ? horizontal_layout.zan_expanded_width
          : tabs::kVerticalTabStripDefaultUncollapsedWidth;
      // Animate the complete floating frame, including its outer padding.
      const int zan_decoration = zan::IsShellEnabled()
          ? zan::FlyoutWindowInset(is_fullscreen(layout_data_->window_state), false) + ${flyoutExtraPadding} : 0;
      // A pinned card is ${flyoutExtraPadding} DIP narrower than the floating one and its rows
      // have that much less padding. When a pin ends a hover motion, the frame
      // already presented is restated as the pinned width that draws the rows
      // in the same place, and the card leaves from there.
      double zan_pin_factor = -1.0;
      const bool zan_pin_handoff =
          zan::IsShellEnabled() && zan_curve_state &&
          zan_curve_state->last_motion != 0 && zan_decoration > ${flyoutExtraPadding} &&
          vertical_tab_strip_animation.current_motion == TabStripAnimations::kExpand;
      if (zan_pin_handoff) {
        const int shown = last_vertical_tab_strip_width_;
        const int whole = zan_target_width + ${flyoutExtraPadding};
        last_vertical_tab_strip_width_ = shown < whole
            ? std::max(0, shown - ${flyoutExtraPadding})
            : zan_target_width + base::ClampRound(
                  static_cast<double>(zan_decoration) * (shown - whole) /
                  (zan_decoration - ${flyoutExtraPadding}));
      }
      const bool docking_from_outside =
          zan::IsShellEnabled() &&
          vertical_tab_strip_animation.current_motion == TabStripAnimations::kExpand &&
          last_vertical_tab_strip_width_ > zan_target_width;
      // Once the whole card is visible, docking removes only its decoration.
      const int gap = std::max(0, zan_target_width - horizontal_layout.vertical_tab_strip_width);
      if (zan_pin_handoff) {
        const double hover = last_vertical_tab_strip_width_ -
                             horizontal_layout.vertical_tab_strip_width;
        zan_pin_factor = std::clamp(
            docking_from_outside ? (hover - gap) / zan_decoration
                                 : hover / (gap + zan_decoration), 0.0, 1.0);
      }
      const double zan_hover_factor =
          zan_curve_state
              ? ComputeZanHoverWidthFactor(
                    vertical_tab_strip_animation.expand_on_hover_width,
                    vertical_tab_strip_animation.current_motion ==
                        TabStripAnimations::kExpandOnHover,
                    vertical_tab_strip_animation.current_motion ==
                        TabStripAnimations::kCollapseOnHover,
                    zan_curve_state, zan_pin_factor)
              : vertical_tab_strip_animation.expand_on_hover_width;
      const int vertical_tab_strip_hover_width = base::ClampRound(
          gap * (docking_from_outside ? 1.0 : zan_hover_factor) +
          zan_decoration * zan_hover_factor);`,
      "tabbed_layout:zen_hover_width_factor"
    );
    out = replaceOnce(out, "        const int target_width =\n            views().vertical_tab_strip_region_view->uncollapsed_width();",
      `        const int target_width = zan::IsShellEnabled() ? zan_target_width :
            views().vertical_tab_strip_region_view->uncollapsed_width();`,
      "tabbed_layout:clamp_dock_target");
    out = replaceOnce(out,
      "      } else {\n        last_vertical_tab_strip_width_ = vertical_tab_strip_width;",
      "      }\n      if (zan::IsShellEnabled() || vertical_tab_strip_animation.current_motion !=\n" +
      "          TabStripAnimations::kExpand) {\n        last_vertical_tab_strip_width_ = vertical_tab_strip_width;",
      "tabbed_layout:remember_presented_frame");
    out = replaceOnce(
      out,
      `      // Let the vertical tab strip animate out over the content.
      if (vertical_tab_strip_animation.current_motion) {
        clip_content_for_animation =
            vertical_tab_strip_animation.is_expanding_or_collapsing();
        unclipped_contents_region.Inset(
            gfx::Insets::TLBR(0, tabs::kVerticalTabStripCollapsedWidth, 0, 0));
      } else {
        unclipped_contents_region.Inset(gfx::Insets::TLBR(
            0, horizontal_layout.vertical_tab_strip_width, 0, 0));
      }`,
      `      // Let the vertical tab strip animate out over the content.
      if (vertical_tab_strip_animation.current_motion) {
        clip_content_for_animation =
            vertical_tab_strip_animation.is_expanding_or_collapsing();
        // ZAN_VTS_ZERO_DIP_SINGLE_REFLOW_V2
        const int zan_collapsed_w =
            views().vertical_tab_strip_region_view->GetMinimumSize().width();
        unclipped_contents_region.Inset(gfx::Insets::TLBR(
            0, zan_collapsed_w == 0 ? 0 : zan_collapsed_w - GetVerticalTabStripContentOverlap(), 0, 0));
      } else {
        unclipped_contents_region.Inset(gfx::Insets::TLBR(
            0, inset_amount, 0, 0));
      }`,
      "browser_view_tabbed_layout_impl:vts_zero_dip_single_reflow"
    );
    return out;
  }
);

patchFile(
  "chrome/app/chrome_main_delegate.cc",
  "ZAN_AUTO_PIP_FEATURE_V3",
  (src) => {
    let out = src;
    const v3Block = `  // ZAN_AUTO_PIP_FEATURE_V3: Enable browser-initiated automatic Picture-in-Picture
  // and (on Windows) device-respecting Fluent OverlayScrollbar unless disabled.
  if (is_browser && !command_line.HasSwitch("disable-zan-shell")) {
    auto* mutable_cl = base::CommandLine::ForCurrentProcess();
    auto has_feature_token = [](const std::string& list,
                                std::string_view target) {
      for (std::string_view token : base::SplitStringPiece(
               list, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
        const size_t sep = token.find_first_of(":<");
        if (token.substr(0, sep) == target) {
          return true;
        }
      }
      return false;
    };
    const std::string disabled =
        mutable_cl->GetSwitchValueASCII(switches::kDisableFeatures);
    std::string enabled =
        mutable_cl->GetSwitchValueASCII(switches::kEnableFeatures);
    bool changed = false;
    auto maybe_enable = [&](std::string_view token_name,
                            std::string_view full_spec) {
      if (!has_feature_token(disabled, token_name) &&
          !has_feature_token(enabled, token_name)) {
        enabled = enabled.empty() ? std::string(full_spec)
                                  : enabled + "," + std::string(full_spec);
        changed = true;
      }
    };
    maybe_enable("BrowserInitiatedAutomaticPictureInPicture",
                 "BrowserInitiatedAutomaticPictureInPicture");
#if BUILDFLAG(IS_WIN)
    maybe_enable("OverlayScrollbar", "OverlayScrollbar:mode/device");
#endif
    if (changed) {
      mutable_cl->RemoveSwitch(switches::kEnableFeatures);
      mutable_cl->AppendSwitchASCII(switches::kEnableFeatures, enabled);
    }
  }`;

    if (out.includes("ZAN_AUTO_PIP_FEATURE_V2")) {
      return replaceOnce(
        out,
        `  // ZAN_AUTO_PIP_FEATURE_V2: Enable browser-initiated automatic Picture-in-Picture
  // for playing videos on tab switch unless Zan shell or the feature is disabled.
  if (is_browser && !command_line.HasSwitch("disable-zan-shell")) {
    auto* mutable_cl = base::CommandLine::ForCurrentProcess();
    constexpr std::string_view kAutoPipFeature =
        "BrowserInitiatedAutomaticPictureInPicture";
    auto has_feature_token = [](const std::string& list,
                                std::string_view target) {
      for (std::string_view token : base::SplitStringPiece(
               list, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
        const size_t sep = token.find_first_of(":<");
        if (token.substr(0, sep) == target) {
          return true;
        }
      }
      return false;
    };
    const std::string disabled =
        mutable_cl->GetSwitchValueASCII(switches::kDisableFeatures);
    const std::string enabled =
        mutable_cl->GetSwitchValueASCII(switches::kEnableFeatures);
    if (!has_feature_token(disabled, kAutoPipFeature) &&
        !has_feature_token(enabled, kAutoPipFeature)) {
      mutable_cl->RemoveSwitch(switches::kEnableFeatures);
      mutable_cl->AppendSwitchASCII(
          switches::kEnableFeatures,
          enabled.empty() ? std::string(kAutoPipFeature)
                          : enabled + "," + std::string(kAutoPipFeature));
    }
  }`,
        v3Block,
        "chrome_main_delegate:upgrade_v2_to_v3"
      );
    }
    if (out.includes("ZAN_AUTO_PIP_FEATURE_V1")) {
      if (!out.includes('#include "base/strings/string_split.h"')) {
        out = replaceOnce(
          out,
          '#include "base/command_line.h"',
          '#include "base/command_line.h"\n#include "base/strings/string_split.h"',
          "chrome_main_delegate:upgrade_v1_string_split"
        );
      }
      return replaceOnce(
        out,
        `  // ZAN_AUTO_PIP_FEATURE_V1: Enable browser-initiated automatic Picture-in-Picture
  // for playing videos on tab switch unless Zan shell or the feature is disabled.
  if (is_browser && !command_line.HasSwitch("disable-zan-shell")) {
    auto* mutable_cl = base::CommandLine::ForCurrentProcess();
    const std::string disabled =
        mutable_cl->GetSwitchValueASCII(switches::kDisableFeatures);
    const std::string enabled =
        mutable_cl->GetSwitchValueASCII(switches::kEnableFeatures);
    constexpr char kAutoPipFeature[] =
        "BrowserInitiatedAutomaticPictureInPicture";
    if (disabled.find(kAutoPipFeature) == std::string::npos &&
        enabled.find(kAutoPipFeature) == std::string::npos) {
      mutable_cl->RemoveSwitch(switches::kEnableFeatures);
      mutable_cl->AppendSwitchASCII(
          switches::kEnableFeatures,
          enabled.empty() ? std::string(kAutoPipFeature)
                          : enabled + "," + kAutoPipFeature);
    }
  }`,
        v3Block,
        "chrome_main_delegate:upgrade_v1_to_v3"
      );
    }

    out = replaceOnce(
      out,
      '#include "base/command_line.h"',
      '#include "base/base_switches.h"\n#include "base/command_line.h"\n#include "base/strings/string_split.h"',
      "chrome_main_delegate:base_switches_include"
    );
    out = replaceOnce(
      out,
      "  const bool is_browser = !command_line.HasSwitch(switches::kProcessType);",
      `  const bool is_browser = !command_line.HasSwitch(switches::kProcessType);\n${v3Block}`,
      "chrome_main_delegate:enable_v3_features"
    );
    return out;
  }
);

// ZAN_OPEN_LINK_IN_PEEK_V1: "Open link in Peek" in the web page link context
// menu (Views on Windows/Linux, and the Cocoa menu macOS builds from the same
// model). The zan:: functions live in chrome/browser/ui/zan/
// zan_peek_entry_points.cc (linked into the browser through
// //chrome/browser/ui/zan); they are declared here so the upstream
// renderer_context_menu target needs no new BUILD.gn dep. The command id is
// zan::kZanOpenLinkInPeekCommandId (zan_peek_policy.h); 50110 is unused in M160
// chrome_command_ids.h.
patchFile("chrome/browser/renderer_context_menu/render_view_context_menu.cc", "ZAN_OPEN_LINK_IN_PEEK_V1", (src) => {
  let out = replaceOnce(
    src,
    "using extensions::MenuManager;\n\nnamespace {\n",
    `using extensions::MenuManager;

// ZAN_OPEN_LINK_IN_PEEK_V1: defined in chrome/browser/ui/zan/zan_peek_entry_points.cc.
namespace zan {
inline constexpr int kZanOpenLinkInPeekCommandId = 50110;
bool ShouldOfferPeekForLink(content::WebContents* source, const GURL& link_url);
bool OpenLinkInPeek(content::WebContents* source,
                    const GURL& url,
                    const content::Referrer& referrer,
                    const std::optional<url::Origin>& initiator_origin);
}  // namespace zan

namespace {
`,
    "context_menu_peek:declarations"
  );
  // Not in the UMA command table: skip the "Shown" histogram instead of
  // logging "Update UmaEnumForCommand()" for every link menu.
  out = replaceOnce(
    out,
    "void RenderViewContextMenu::RecordShownItem(int id, bool is_submenu) {\n",
    `void RenderViewContextMenu::RecordShownItem(int id, bool is_submenu) {
  if (id == zan::kZanOpenLinkInPeekCommandId) {
    return;
  }
`,
    "context_menu_peek:shown_metric"
  );
  out = replaceOnce(
    out,
    `        menu_model_.SetElementIdentifierAt(command_index,
                                           kOpenLinkInSplitMenuItem);
      }
    }
#endif

    if (params_.link_url.is_valid()) {
      AppendProtocolHandlerSubMenu();
    }
`,
    `        menu_model_.SetElementIdentifierAt(command_index,
                                           kOpenLinkInSplitMenuItem);
      }
    }
#endif

    if (show_open_in_new_tab &&
        zan::ShouldOfferPeekForLink(source_web_contents_, params_.link_url)) {
      menu_model_.AddItem(zan::kZanOpenLinkInPeekCommandId,
                          u"Open link in Peek");
    }

    if (params_.link_url.is_valid()) {
      AppendProtocolHandlerSubMenu();
    }
`,
    "context_menu_peek:append_item"
  );
  out = replaceOnce(
    out,
    `      enterprise_isolated_mode::IsolatedModeReplacesIncognito(GetProfile());

  switch (id) {
    case IDC_BACK:
`,
    `      enterprise_isolated_mode::IsolatedModeReplacesIncognito(GetProfile());

  if (id == zan::kZanOpenLinkInPeekCommandId) {
    return navigation_allowed && IsOpenLinkAllowedByDlp(params_.link_url) &&
           zan::ShouldOfferPeekForLink(source_web_contents_, params_.link_url);
  }

  switch (id) {
    case IDC_BACK:
`,
    "context_menu_peek:enabled"
  );
  // Before RenderViewContextMenuBase::ExecuteCommand(): its RecordUsedItem()
  // hits NOTREACHED() for ids missing from the UMA command table.
  return replaceOnce(
    out,
    `void RenderViewContextMenu::ExecuteCommand(int id, int event_flags) {
  RenderViewContextMenuBase::ExecuteCommand(id, event_flags);
`,
    `void RenderViewContextMenu::ExecuteCommand(int id, int event_flags) {
  if (id == zan::kZanOpenLinkInPeekCommandId) {
    command_executed_ = true;
    zan::OpenLinkInPeek(source_web_contents_, params_.link_url,
                        CreateReferrer(params_.link_url, params_),
                        params_.frame_origin);
    return;
  }
  RenderViewContextMenuBase::ExecuteCommand(id, event_flags);
`,
    "context_menu_peek:execute"
  );
});

// ZAN_ALT_CLICK_PEEK_V1: Alt/Option+click on an http(s) link opens Peek
// instead of downloading the link target. Blink turns an Alt-only click into a
// DOWNLOAD navigation policy, which reaches the browser as
// RenderFrameHostImpl::DownloadURL -> DownloadManagerImpl::DownloadUrl, never
// as a navigation. DownloadUrl() calls SanitizeDownloadParameters() (full
// request: referrer, redirect mode, suggested name, frame) and then, in the
// same call stack and before any network request, CheckDownloadAllowed() (can
// deny). The zan:: side requires a trusted Alt-only press recorded on the tab
// moments earlier. Defined in chrome/browser/ui/zan/zan_peek_entry_points.cc.
patchFile("chrome/browser/download/chrome_download_manager_delegate.cc", "ZAN_ALT_CLICK_PEEK_V1", (src) => {
  let out = replaceOnce(
    src,
    "using ConnectionType = net::NetworkChangeNotifier::ConnectionType;\n",
    `using ConnectionType = net::NetworkChangeNotifier::ConnectionType;

// ZAN_ALT_CLICK_PEEK_V1: defined in chrome/browser/ui/zan/zan_peek_entry_points.cc.
namespace zan {
void ClaimDownloadForPeek(const download::DownloadUrlParameters& params);
bool TakeDownloadForPeek(content::WebContents* web_contents, const GURL& url);
}  // namespace zan
`,
    "download_delegate_peek:declarations"
  );
  out = replaceOnce(
    out,
    `      params->set_url(std::move(safe_url));
    }
  }
}

void ChromeDownloadManagerDelegate::OpenDownloadUsingPlatformHandler(`,
    `      params->set_url(std::move(safe_url));
    }
  }
  zan::ClaimDownloadForPeek(*params);
}

void ChromeDownloadManagerDelegate::OpenDownloadUsingPlatformHandler(`,
    "download_delegate_peek:claim"
  );
  return replaceOnce(
    out,
    `    content::CheckDownloadAllowedCallback check_download_allowed_cb) {
  CHECK_CURRENTLY_ON(BrowserThread::UI, base::NotFatalUntil::M161);
`,
    `    content::CheckDownloadAllowedCallback check_download_allowed_cb) {
  CHECK_CURRENTLY_ON(BrowserThread::UI, base::NotFatalUntil::M161);
  if (content_initiated &&
      zan::TakeDownloadForPeek(web_contents_getter.Run(), url)) {
    OnCheckDownloadAllowedFailed(std::move(check_download_allowed_cb));
    return;
  }
`,
    "download_delegate_peek:take"
  );
});

// ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1: Blink sends Alt+clicked links and forms
// alike as DownloadURL(url, kFollow), dropping method and body. Carry the
// request context (HYPERLINK vs FORM/DOWNLOAD) and the navigation's input start
// (the click event time, only on FrameLoadRequest) to DownloadUrlParameters,
// for chrome/browser/ui/zan/zan_peek_entry_points.cc.
patchFile("third_party/blink/renderer/platform/loader/fetch/resource_request.h", "ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1", (src) => {
  const out = replaceOnce(
    src,
    "  void SetHasTextFragmentToken(bool);\n",
    `  void SetHasTextFragmentToken(bool);

  // ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1: FrameLoadRequest::GetInputStartTime().
  base::TimeTicks ZanInputStartTime() const { return zan_input_start_time_; }
  void SetZanInputStartTime(base::TimeTicks time) {
    zan_input_start_time_ = time;
  }
`,
    "download_hyperlink_signal:resource_request_accessors"
  );
  return replaceOnce(
    out,
    "  bool has_text_fragment_token_ : 1;\n",
    "  bool has_text_fragment_token_ : 1;\n  base::TimeTicks zan_input_start_time_;\n",
    "download_hyperlink_signal:resource_request_member"
  );
});

patchFile("third_party/blink/renderer/core/loader/frame_loader.cc", "ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1", (src) =>
  replaceOnce(
    src,
    "  resource_request.SetHasTextFragmentToken(text_fragment_token);\n",
    `  resource_request.SetHasTextFragmentToken(text_fragment_token);
  // ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1
  resource_request.SetZanInputStartTime(request.GetInputStartTime());
`,
    "download_hyperlink_signal:frame_loader"
  )
);

patchFile("third_party/blink/public/mojom/frame/frame.mojom", "ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1", (src) =>
  replaceOnce(
    src,
    `  // True when the download was preceded by a recent gesture from the user.
  bool has_user_gesture = false;
};
`,
    `  // True when the download was preceded by a recent gesture from the user.
  bool has_user_gesture = false;

  // ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1: a followed link (request context
  // HYPERLINK), and its navigation's input start (click event time).
  bool is_hyperlink_navigation = false;
  mojo_base.mojom.TimeTicks input_start;
};
`,
    "download_hyperlink_signal:mojom"
  )
);

patchFile("third_party/blink/renderer/core/frame/local_frame.cc", "ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1", (src) =>
  replaceOnce(
    src,
    "  params->has_user_gesture = request.HasUserGesture();\n",
    `  params->has_user_gesture = request.HasUserGesture();
  // ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1
  params->is_hyperlink_navigation =
      request.GetRequestContext() ==
      mojom::blink::RequestContextType::HYPERLINK;
  params->input_start = request.ZanInputStartTime();
`,
    "download_hyperlink_signal:local_frame"
  )
);

patchFile("content/browser/renderer_host/render_frame_host_impl.cc", "ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1", (src) =>
  replaceOnce(
    src,
    `  parameters->set_has_user_gesture(blink_parameters->has_user_gesture &&
                                   HasTransientUserActivation());
`,
    `  parameters->set_has_user_gesture(blink_parameters->has_user_gesture &&
                                   HasTransientUserActivation());
  // ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1 (renderer hints).
  parameters->set_is_hyperlink_navigation(
      blink_parameters->is_hyperlink_navigation);
  parameters->set_input_start(blink_parameters->input_start);
`,
    "download_hyperlink_signal:render_frame_host"
  )
);

patchFile("components/download/public/common/download_url_parameters.h", "ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1", (src) => {
  let out = replaceOnce(
    src,
    '#include "base/functional/callback.h"\n',
    '#include "base/functional/callback.h"\n#include "base/time/time.h"\n',
    "download_hyperlink_signal:time_include"
  );
  out = replaceOnce(
    out,
    `  void set_has_user_gesture(bool has_user_gesture) {
    has_user_gesture_ = has_user_gesture;
  }
`,
    `  void set_has_user_gesture(bool has_user_gesture) {
    has_user_gesture_ = has_user_gesture;
  }

  // ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1: blink DownloadURLParams fields.
  void set_is_hyperlink_navigation(bool is_hyperlink_navigation) {
    is_hyperlink_navigation_ = is_hyperlink_navigation;
  }
  void set_input_start(base::TimeTicks input_start) {
    input_start_ = input_start;
  }
`,
    "download_hyperlink_signal:setter"
  );
  out = replaceOnce(
    out,
    "  bool has_user_gesture() const { return has_user_gesture_; }\n",
    `  bool has_user_gesture() const { return has_user_gesture_; }
  bool is_hyperlink_navigation() const { return is_hyperlink_navigation_; }
  base::TimeTicks input_start() const { return input_start_; }
`,
    "download_hyperlink_signal:getter"
  );
  return replaceOnce(
    out,
    "  bool has_user_gesture_;\n",
    "  bool has_user_gesture_;\n  bool is_hyperlink_navigation_ = false;\n  base::TimeTicks input_start_;\n",
    "download_hyperlink_signal:member"
  );
});

runRegisteredPatches();
fs.writeFileSync(patchStatePath, JSON.stringify(patchState, null, 2) + "\n", "utf8");
console.log("All Zan overlays and hooks applied.");
