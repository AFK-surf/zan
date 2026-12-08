#!/usr/bin/env node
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

function patchFile(relPath, marker, transform) {
  const fullPath = path.join(chromiumSrc, relPath);
  const original = fs.readFileSync(fullPath, "utf8");
  if (original.includes(marker)) {
    console.log(`already patched: ${relPath}`);
    return;
  }
  const updated = transform(original);
  if (updated === original || !updated.includes(marker)) {
    throw new Error(`Failed to apply Zan hook to ${relPath}`);
  }
  fs.writeFileSync(fullPath, updated, "utf8");
  console.log(`patched: ${relPath}`);
}

copyTree(overlayDir, chromiumSrc);

patchFile("chrome/browser/ui/tabs/tab_strip_prefs.cc", "// ZAN_DEFAULT_VERTICAL_TABS", (src) =>
  replaceOnce(
    src,
    "registry->RegisterBooleanPref(prefs::kVerticalTabsEnabled, false);",
    "registry->RegisterBooleanPref(prefs::kVerticalTabsEnabled, true);  // ZAN_DEFAULT_VERTICAL_TABS",
    "tab_strip_prefs:default_vertical_tabs"
  )
);

patchFile("chrome/browser/ui/webui/chrome_web_ui_configs.cc", "ZanShellUIConfig", (src) => {
  let out = replaceOnce(
    src,
    '#include "chrome/browser/ui/webui/webui_toolbar/webui_toolbar_ui.h"',
    '#include "chrome/browser/ui/webui/webui_toolbar/webui_toolbar_ui.h"\n#include "chrome/browser/ui/zan/zan_shell_ui.h"',
    "chrome_web_ui_configs:include"
  );
  out = replaceOnce(
    out,
    "map.AddWebUIConfig(std::make_unique<WebUIToolbarConfig>());",
    "map.AddWebUIConfig(std::make_unique<WebUIToolbarConfig>());\n  map.AddWebUIConfig(std::make_unique<zan::ZanShellUIConfig>());",
    "chrome_web_ui_configs:register"
  );
  return out;
});

patchFile("chrome/browser/ui/webui/BUILD.gn", '"//chrome/browser/ui/zan"', (src) =>
  replaceOnce(
    src,
    '    "//chrome/browser/glic",\n    "//chrome/browser/ui/webui/about",',
    '    "//chrome/browser/glic",\n    "//chrome/browser/ui/webui/about",\n    "//chrome/browser/ui/zan",',
    "webui_build_gn:zan_dep"
  )
);

patchFile("chrome/browser/ui/startup/BUILD.gn", "ZAN_STARTUP_PUBLIC_HOOKS_V2", (src) => {
  let out = src;
  // Expose zan_hooks via source_set("startup") public_deps so BOTH
  // //chrome/browser/ui/startup:impl and //chrome/browser:browser
  // (chrome/browser/app_controller_mac.mm) can include zan_hooks.h cleanly
  // under `gn check` without touching chrome/browser/BUILD.gn.
  out = replaceOnce(
    out,
    '    public_deps += [\n      ":startup_tab",',
    '    public_deps += [\n      ":startup_tab",\n      "//chrome/browser/ui/zan:zan_hooks",  # ZAN_STARTUP_PUBLIC_HOOKS_V2',
    "startup_build_gn:public_zan_hooks_dep"
  );
  if (out.includes('      "//chrome/browser/ui/zan:zan_hooks",\n      "//chrome/browser/ui/zan:zan_switches",')) {
    out = replaceOnce(
      out,
      '      "//chrome/browser/ui/zan:zan_hooks",\n      "//chrome/browser/ui/zan:zan_switches",',
      '      "//chrome/browser/ui/zan:zan_switches",',
      "startup_build_gn:dedupe_impl_zan_hooks_dep"
    );
  } else if (!out.includes('"//chrome/browser/ui/zan:zan_switches"')) {
    out = replaceOnce(
      out,
      '    deps += [\n      ":startup_tab",\n      "//apps",',
      '    deps += [\n      ":startup_tab",\n      "//apps",\n      "//chrome/browser/ui/zan:zan_switches",',
      "startup_build_gn:impl_zan_switches_dep"
    );
  }
  return out;
});

patchFile("chrome/browser/ui/startup/startup_browser_creator_impl.cc", "ZAN_ATC_EXTERNAL_LINKS_V2", (src) => {
  let out = src;
  // Upgrade cleanly from V1 if re-applied onto an already-patched tree.
  const v1BlockStart =
    "  // ZAN_ATC_EXTERNAL_LINKS_V1: Route matching external HTTP(S) links through";
  const v1BlockEnd =
    "  const bool create_new_browser =\n      !browser ||\n      browser->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL;";
  if (out.includes(v1BlockStart)) {
    const s = out.indexOf(v1BlockStart);
    const e = out.indexOf(v1BlockEnd, s);
    if (s >= 0 && e > s) {
      out = out.slice(0, s) + out.slice(e);
    }
    out = out.replace(
      "  for (auto& tab : *zan_effective_tabs) {",
      "  for (auto& tab : tabs) {"
    );
  }
  if (!out.includes('#include "chrome/browser/ui/zan/zan_hooks.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/startup/startup_browser_creator_impl.h"',
      '#include "chrome/browser/ui/startup/startup_browser_creator_impl.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"',
      "startup_browser_creator_impl:include_zan_hooks"
    );
  }
  out = replaceOnce(
    out,
    `BrowserWindowInterface* StartupBrowserCreatorImpl::OpenURLsInBrowser(
    BrowserWindowInterface* browser,
    chrome::startup::IsProcessStartup process_startup,
    const std::vector<GURL>& urls) {
  StartupTabs tabs;
  UrlsToTabs(urls, &tabs);
  return OpenTabsInBrowser(browser, process_startup, tabs, TabOverWrite::kNo);
}`,
    `BrowserWindowInterface* StartupBrowserCreatorImpl::OpenURLsInBrowser(
    BrowserWindowInterface* browser,
    chrome::startup::IsProcessStartup process_startup,
    const std::vector<GURL>& urls) {
  // ZAN_ATC_EXTERNAL_LINKS_V2: Route direct external HTTP(S) URLs before
  // creating a fallback window, honoring --open-in-background.
  if (!headless::ShouldProcessHeadlessCommands() &&
      (!profile_ ||
       (!profile_->IsOffTheRecord() && !profile_->IsGuestSession())) &&
      (!browser || !browser->GetProfile() ||
       (!browser->GetProfile()->IsOffTheRecord() &&
        !browser->GetProfile()->IsGuestSession())) &&
      !command_line_->HasSwitch(switches::kIncognito) &&
      !command_line_->HasSwitch(switches::kGuest) &&
      !command_line_->HasSwitch(switches::kOpenInNewWindow)) {
    const bool zan_open_in_bg =
        command_line_->HasSwitch(switches::kOpenInBackground);
    std::vector<GURL> zan_remaining_urls;
    bool zan_any_routed = false;
    for (const GURL& url : urls) {
      if (url.SchemeIsHTTPOrHTTPS() &&
          zan::TryRouteExternalUrl(url, browser, /*is_untrusted_launch=*/false,
                                   zan_open_in_bg)) {
        zan_any_routed = true;
      } else {
        zan_remaining_urls.push_back(url);
      }
    }
    if (zan_any_routed) {
      if (zan_remaining_urls.empty()) {
        return browser;
      }
      StartupTabs remaining_tabs;
      UrlsToTabs(zan_remaining_urls, &remaining_tabs);
      return OpenTabsInBrowser(browser, process_startup, remaining_tabs,
                               TabOverWrite::kNo);
    }
  }
  StartupTabs tabs;
  UrlsToTabs(urls, &tabs);
  return OpenTabsInBrowser(browser, process_startup, tabs, TabOverWrite::kNo);
}`,
    "startup_browser_creator_impl:atc_open_urls"
  );
  out = replaceOnce(
    out,
    `  StartupTabs tabs = std::move(result.tabs);

  // Return immediately if we start an async restore, since the remainder of
  // that process is self-contained.`,
    `  StartupTabs tabs = std::move(result.tabs);

  // ZAN_ATC_EXTERNAL_LINKS_V2: Route ONLY true external command-line HTTP(S)
  // URLs (both cold process startup and warm launches) BEFORE session restore
  // or fallback window creation. Never route normal startup prefs_tabs,
  // reset_tabs, NTP, or kPinned tabs.
  if (result.launch_result == LaunchResult::kWithGivenUrls &&
      !is_incognito_or_guest && !is_post_crash_launch &&
      !profile_->IsGuestSession() &&
      !headless::ShouldProcessHeadlessCommands() &&
      !command_line_->HasSwitch(switches::kIncognito) &&
      !command_line_->HasSwitch(switches::kGuest) &&
      !command_line_->HasSwitch(switches::kOpenInNewWindow) &&
      !command_line_->HasSwitch(switches::kSameTab)) {
    const bool zan_open_in_bg =
        command_line_->HasSwitch(switches::kOpenInBackground);
    BrowserWindowInterface* zan_source =
        GetExistingBrowserForOpenBehavior(profile_, process_startup);
    StartupTabs zan_remaining;
    bool zan_any_routed = false;
    bool zan_any_cmd_remaining = false;
    for (const auto& tab : tabs) {
      if (tab.type == StartupTab::Type::kNormal &&
          tab.url.SchemeIsHTTPOrHTTPS() &&
          zan::TryRouteExternalUrl(tab.url, zan_source,
                                   tab.is_untrusted_launch, zan_open_in_bg)) {
        zan_any_routed = true;
      } else {
        if (tab.type == StartupTab::Type::kNormal &&
            tab.url.SchemeIsHTTPOrHTTPS()) {
          zan_any_cmd_remaining = true;
        }
        zan_remaining.push_back(tab);
      }
    }
    if (zan_any_routed) {
      if (!zan_any_cmd_remaining) {
        return;
      }
      tabs = std::move(zan_remaining);
    }
  }

  // Return immediately if we start an async restore, since the remainder of
  // that process is self-contained.`,
    "startup_browser_creator_impl:atc_determine_urls_and_launch"
  );
  return out;
});

patchFile("chrome/browser/app_controller_mac.mm", "ZAN_ATC_MAC_OPEN_URLS_V1", (src) => {
  let out = replaceOnce(
    src,
    '#include "chrome/browser/ui/browser_mac.h"',
    '#include "chrome/browser/ui/browser_mac.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"',
    "app_controller_mac:include_zan_hooks"
  );
  out = replaceOnce(
    out,
    `  BrowserWindowInterface* browser =
      ProfileBrowserCollection::GetForProfile(profile)->FindTabbedBrowser();
  int startupIndex = TabStripModel::kNoTab;`,
    `  BrowserWindowInterface* browser =
      ProfileBrowserCollection::GetForProfile(profile)->FindTabbedBrowser();
  // ZAN_ATC_MAC_OPEN_URLS_V1: Route matching external HTTP(S) links BEFORE
  // creating a fallback window (0-window Dock launch) and BEFORE closing a
  // Host's sole NTP tab (which would close the Host and destroy a routed Member).
  const StartupTabs* zan_effective_tabs = &tabs;
  StartupTabs zan_remaining_tabs;
  if (!profile->IsOffTheRecord() && !profile->IsGuestSession()) {
    bool zan_any_routed = false;
    for (const auto& tab : tabs) {
      if (tab.type == StartupTab::Type::kNormal &&
          tab.url.SchemeIsHTTPOrHTTPS() &&
          zan::TryRouteExternalUrl(tab.url, browser, tab.is_untrusted_launch,
                                   /*open_in_background=*/false)) {
        zan_any_routed = true;
      } else {
        zan_remaining_tabs.push_back(tab);
      }
    }
    if (zan_any_routed) {
      if (zan_remaining_tabs.empty()) {
        return;
      }
      zan_effective_tabs = &zan_remaining_tabs;
    }
  }
  int startupIndex = TabStripModel::kNoTab;`,
    "app_controller_mac:atc_pre_window_route"
  );
  out = replaceOnce(
    out,
    `  launch.OpenTabsInBrowser(browser, chrome::startup::IsProcessStartup::kNo,
                           tabs, StartupBrowserCreatorImpl::TabOverWrite::kNo);

  // This NTP check should be replaced once https://crbug.com/41261582 is fixed.
  if (startupIndex != TabStripModel::kNoTab &&`,
    `  launch.OpenTabsInBrowser(browser, chrome::startup::IsProcessStartup::kNo,
                           *zan_effective_tabs,
                           StartupBrowserCreatorImpl::TabOverWrite::kNo);

  // This NTP check should be replaced once https://crbug.com/41261582 is fixed.
  if (startupIndex != TabStripModel::kNoTab &&
      browser->GetTabStripModel()->count() > 1 &&`,
    "app_controller_mac:atc_effective_tabs_and_ntp_guard"
  );
  return out;
});

patchFile("chrome/browser/ui/startup/infobar_utils.cc", "ZAN_SUPPRESS_CRASH_BUBBLE_V2", (src) => {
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
  return out;
});

patchFile("chrome/browser/ui/views/frame/BUILD.gn", "ZAN_FRAME_DEPS_V3", (src) => {
  let out = src;
  if (!out.includes('"//chrome/browser/ui/zan",')) {
    out = replaceOnce(
      out,
      '    "//chrome/browser/ui/web_applications",\n    "//ui/base/dragdrop:types",',
      '    "//chrome/browser/ui/web_applications",\n    "//chrome/browser/ui/zan",\n    "//ui/base/dragdrop:types",',
      "frame_build_gn:zan_dep"
    );
  }
  if (!out.includes("ZAN_FRAME_WIN_DEPS_V2")) {
    if (out.includes("ZAN_FRAME_WIN_DEPS")) {
      out = replaceOnce(
        out,
        '      # ZAN_FRAME_WIN_DEPS\n      "//chrome/browser/ui/zan:zan_switches",',
        '      # ZAN_FRAME_WIN_DEPS_V2\n      "//chrome/browser/ui/zan:zan_hooks",\n      "//chrome/browser/ui/zan:zan_switches",',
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
  if (out.includes("# ZAN_FRAME_DEPS_V2")) {
    out = replaceOnce(
      out,
      "# ZAN_FRAME_DEPS_V2",
      "# ZAN_FRAME_DEPS_V3",
      "frame_build_gn:upgrade_marker_v2_to_v3"
    );
  } else {
    out = replaceOnce(
      out,
      'source_set("multi_contents_view_impl") {\n  sources = [ "multi_contents_view.cc" ]\n  public_deps = [ ":multi_contents_view" ]\n  deps = [',
      'source_set("multi_contents_view_impl") {\n  sources = [ "multi_contents_view.cc" ]\n  public_deps = [ ":multi_contents_view" ]\n  deps = [\n    # ZAN_FRAME_DEPS_V3\n    "//chrome/browser/ui/zan:zan_hooks",',
      "frame_build_gn:multi_contents_view_deps"
    );
  }
  return out;
});

patchFile("chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc", "ZAN_VTS_MEMBER_BROWSER_V3", (src) => {
  let out = src;
  if (!out.includes('#include "chrome/browser/ui/zan/zan_shell_view.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/views/frame/shadow_frame_view.h"',
      '#include "chrome/browser/ui/views/frame/shadow_frame_view.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "chrome/browser/ui/zan/zan_shell_view.h"\n#include "chrome/browser/ui/zan/zan_switches.h"',
      "vts:includes"
    );
  } else if (!out.includes('#include "chrome/browser/ui/zan/zan_hooks.h"')) {
    out = replaceOnce(
      out,
      '#include "chrome/browser/ui/zan/zan_shell_view.h"',
      '#include "chrome/browser/ui/zan/zan_hooks.h"\n#include "chrome/browser/ui/zan/zan_shell_view.h"',
      "vts:include_zan_hooks"
    );
  }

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
        "vts:upgrade_shell_v1_to_v3"
      );
    } else {
      out = replaceOnce(
        out,
        `  if (zan::IsShellEnabled() && !zan::IsMemberBrowser(browser_view->browser())) {\n    auto* zan_shell = AddChildView(std::make_unique<zan::ZanShellView>(\n        browser_view->browser(), state_controller_, this));\n    zan_shell->SetProperty(views::kViewIgnoredByLayoutKey, true);\n  }`,
        zanShellMountBlock,
        "vts:upgrade_shell_v2_to_v3"
      );
    }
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

  // ZAN_VTS_MEMBER_BROWSER_V2: reparented Route D member browsers render only
  // WebContents inside the host's content rect (zero sidebar width).
  if (out.includes("ZAN_VTS_MEMBER_BROWSER_V1")) {
    out = replaceOnce(
      out,
      "ZAN_VTS_MEMBER_BROWSER_V1",
      "ZAN_VTS_MEMBER_BROWSER_V3",
      "vts:upgrade_member_v1_to_v3"
    );
  } else if (out.includes("ZAN_VTS_MEMBER_BROWSER_V2")) {
    out = replaceOnce(
      out,
      "ZAN_VTS_MEMBER_BROWSER_V2",
      "ZAN_VTS_MEMBER_BROWSER_V3",
      "vts:upgrade_member_v2_to_v3"
    );
  } else {
    out = replaceOnce(
      out,
      "gfx::Size VerticalTabStripRegionView::GetMinimumSize() const {",
      `gfx::Size VerticalTabStripRegionView::GetMinimumSize() const {
  if (zan::IsMemberBrowser(browser_view()->browser())) {  // ZAN_VTS_MEMBER_BROWSER_V3
    return gfx::Size(0, 0);
  }`,
      "vts:member_min_size"
    );
    out = replaceOnce(
      out,
      "gfx::Size VerticalTabStripRegionView::CalculatePreferredSize(\n    const views::SizeBounds& available_size) const {",
      `gfx::Size VerticalTabStripRegionView::CalculatePreferredSize(
    const views::SizeBounds& available_size) const {
  if (zan::IsMemberBrowser(browser_view()->browser())) {
    return gfx::Size(0, 0);
  }`,
      "vts:member_pref_size"
    );
  }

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

  if (!out.includes("const int top_y = zan_shell->reserved_top_caption_height();")) {
    out = replaceOnce(
      out,
      "  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,",
      `  if (zan::IsMemberBrowser(browser_view()->browser())) {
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

  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,`,
      "vts:layout_zan_shell"
    );
  } else if (!out.includes("resize_area_->SetVisible(false);")) {
    out = replaceOnce(
      out,
      `  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    top_button_container_->SetVisible(false);`,
      `  if (zan::IsMemberBrowser(browser_view()->browser())) {
    top_button_container_->SetVisible(false);
    content_area_view_->SetVisible(false);
    resize_area_->SetVisible(false);
    return;
  }

  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    top_button_container_->SetVisible(false);`,
      "vts:upgrade_member_layout"
    );
  }

  return out;
});

patchFile("chrome/browser/ui/BUILD.gn", '"//chrome/browser/ui/zan:zan_hooks"', (src) =>
  replaceOnce(
    src,
    '  source_set("browser_command_controller_impl") {\n    sources = [ "browser_command_controller.cc" ]\n    public_deps = [ ":browser_command_controller" ]\n    deps = [',
    '  source_set("browser_command_controller_impl") {\n    sources = [ "browser_command_controller.cc" ]\n    public_deps = [ ":browser_command_controller" ]\n    deps = [\n      "//chrome/browser/ui/zan:zan_hooks",',
    "ui_build_gn:command_controller_zan_hooks"
  )
);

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

patchFile("chrome/browser/ui/views/frame/browser_view.cc", "ZAN_WAVE9_MEMBER_LAYOUT_V3", (src) => {
  let out = src;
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

    if (out.includes("if (zan::IsTopToolbarHiddenForBrowser(browser_)) {")) {
      out = replaceOnce(
        out,
        "if (zan::IsTopToolbarHiddenForBrowser(browser_)) {",
        "if (ShouldDrawVerticalTabStrip() && zan::IsTopToolbarHiddenForBrowser(browser_)) {",
        "browser_view:upgrade_toolbar_visible"
      );
    } else if (!out.includes("ShouldDrawVerticalTabStrip() && zan::IsTopToolbarHiddenForBrowser(browser_)")) {
      out = replaceOnce(
        out,
        "bool BrowserView::IsToolbarVisible() const {",
        "bool BrowserView::IsToolbarVisible() const {\n  if (ShouldDrawVerticalTabStrip() && zan::IsTopToolbarHiddenForBrowser(browser_)) {\n    return false;\n  }",
        "browser_view:is_toolbar_visible"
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

  // ZAN_WAVE9_MEMBER_LAYOUT_V3: Route D member browsers have no OS caption
  // buttons (macOS traffic lights / Windows caption controls), so clear frame
  // exclusions dynamically while IsMemberBrowser() is true; when promoted to a
  // standalone top-level window (UnregisterMemberBrowser), full frame exclusions
  // and native resize/maximize/fullscreen capabilities immediately resume while
  // preserving Chromium's live kFullscreenAllowed policy observer.
  const memberLayoutV3Block = `  // ZAN_WAVE9_MEMBER_LAYOUT_V3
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

  if (out.includes("// ZAN_WAVE9_MEMBER_LAYOUT_V2")) {
    out = replaceOnce(
      out,
      "// ZAN_WAVE9_MEMBER_LAYOUT_V2",
      "// ZAN_WAVE9_MEMBER_LAYOUT_V3",
      "browser_view:upgrade_member_layout_v2_to_v3"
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
      memberLayoutV3Block,
      "browser_view:upgrade_member_layout_v1_to_v3"
    );
  } else {
    out = replaceOnce(
      out,
      `  SetLayoutManager(BrowserViewLayout::CreateLayout(
      std::make_unique<BrowserViewLayoutDelegateImpl>(*this), browser(),
      std::move(layout_views)));`,
      memberLayoutV3Block,
      "browser_view:member_layout_delegate"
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
      "  void OnWindowControlsOverlayEnabledChanged();\n  void SetZanCompactMode(bool enabled);",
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
    SetBackground(views::CreateSolidBackground(bg));

    // BrowserView paints to a layer, so this view must do the same to ensure
    // that it paints on top of the BrowserView.
    if (!layer()) {
      SetPaintToLayer();
    }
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
        SetBackground(views::CreateSolidBackground(bg));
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

void BrowserCaptionButtonContainer::OnThemeChanged() {
  if (frame_view_->GetBrowserView()->IsWindowControlsOverlayEnabled() ||
      zan_compact_mode_) {
    const SkColor bg = frame_view_->GetTitlebarColor();
    zan_compact_bg_color_ = bg;
    SetBackground(views::CreateSolidBackground(bg));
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
    SetBackground(
        views::CreateSolidBackground(frame_view_->GetTitlebarColor()));
    // BrowserView paints to a layer, so this must do the same to ensure that it
    // paints on top of the BrowserView.
    if (!layer()) {
      SetPaintToLayer();
    }
  }`,
      "caption_container_win_cc:added_to_widget"
    );

    return out;
  }
);

patchFile(
  "chrome/browser/ui/views/frame/browser_frame_view_win.h",
  "ZanCompactTopbarView",
  (src) => {
    let out = replaceOnce(
      src,
      "#include <array>",
      "#include <array>\n#include <memory>",
      "frame_view_win_h:memory"
    );
    out = replaceOnce(
      out,
      "  // views::View:\n  void OnPaint(gfx::Canvas* canvas) override;\n  void Layout(PassKey) override;",
      "  // views::View:\n  void AddedToWidget() override;\n  void RemovedFromWidget() override;\n  void OnPaint(gfx::Canvas* canvas) override;\n  void Layout(PassKey) override;",
      "frame_view_win_h:widget_lifecycle"
    );
    out = replaceOnce(
      out,
      "  // The container holding the caption buttons (minimize, maximize, close, etc.)\n  raw_ptr<BrowserCaptionButtonContainer> caption_button_container_;",
      `  class ZanCompactTopbarView;
  class ZanCompactHoverMonitor;

  bool IsZanCompactTopbarMode() const;
  gfx::Rect GetZanCompactTopbarBounds() const;
  void SetZanCompactTopbarRevealed(bool revealed);
  void UpdateZanCompactTopbarAppearance();

  raw_ptr<ZanCompactTopbarView> zan_compact_topbar_ = nullptr;
  std::unique_ptr<ZanCompactHoverMonitor> zan_compact_hover_monitor_;
  bool zan_compact_revealed_ = false;

  // The container holding the caption buttons (minimize, maximize, close, etc.)
  raw_ptr<BrowserCaptionButtonContainer> caption_button_container_;`,
      "frame_view_win_h:compact_members"
    );
    return out;
  }
);

patchFile(
  "chrome/browser/ui/views/frame/browser_frame_view_win.cc",
  "ZAN_COMPACT_TOPBAR_WIN_V5",
  (src) => {
    let out = src;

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
      return out;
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
              base::BindOnce(&BrowserFrameViewWin::SetZanCompactTopbarRevealed,
                             base::Unretained(frame_view_), false));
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

    return out;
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
  "ZAN_ARC_INSET_FRAME_V1",
  (src) => {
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
    out = replaceOnce(
      out,
      `void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
  if (!target_content_bounds_) {`,
      `void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
  if (zan::IsShellEnabled() && browser_view_ &&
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
    return out;
  }
);

patchFile(
  "chrome/app/chrome_main_delegate.cc",
  "ZAN_AUTO_PIP_FEATURE_V2",
  (src) => {
    let out = src;
    if (out.includes("ZAN_AUTO_PIP_FEATURE_V1")) {
      if (!out.includes('#include "base/strings/string_split.h"')) {
        out = replaceOnce(
          out,
          '#include "base/command_line.h"',
          '#include "base/command_line.h"\n#include "base/strings/string_split.h"',
          "chrome_main_delegate:upgrade_v1_string_split"
        );
      }
      out = replaceOnce(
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
        "chrome_main_delegate:upgrade_v1_to_v2"
      );
      return out;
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
      `  const bool is_browser = !command_line.HasSwitch(switches::kProcessType);
  // ZAN_AUTO_PIP_FEATURE_V2: Enable browser-initiated automatic Picture-in-Picture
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
      "chrome_main_delegate:enable_auto_pip_feature"
    );
    return out;
  }
);

console.log("All Zan overlays and hooks applied.");
