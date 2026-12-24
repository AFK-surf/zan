// What the declared patches insert for the continue-session default and Route D member restore (#364) and the Peek
// entry points (#376), read from the new side of their hunks (the node applier checked the same text on fixtures).
import test from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { hasSwitch, judge as judgeStackProfiler } from "./stack-profiler-judge.mjs";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
const manifest = JSON.parse(fs.readFileSync(path.join(root, "engine/patches/manifest.json"), "utf8"));

function postImage(rel) {
  const hunks = [];
  for (const p of manifest.apply.patches) {
    for (const block of fs.readFileSync(path.join(root, p), "utf8").split(/^(?=diff --git )/m)) {
      if (!block.startsWith(`diff --git a/${rel} b/${rel}\n`)) continue;
      for (const hunk of block.split(/^@@ [^\n]*@@[^\n]*\n/m).slice(1)) {
        hunks.push(hunk.split(/(?<=\n)/).filter((l) => l[0] === " " || l[0] === "+").map((l) => l.slice(1)).join(""));
      }
    }
  }
  assert.ok(hunks.length, `${rel} is not patched`);
  return hunks.join("\n");
}

test("a Route D member never triggers Chromium's implicit first-window restore", () => {
  const service = postImage("chrome/browser/sessions/session_service.cc");
  assert.ok(service.includes('#include "chrome/browser/sessions/session_service.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"\n'));
  assert.ok(service.includes("bool ShouldTriggerSessionRestoreForBrowser(BrowserWindowInterface* browser) {\n" +
    "  // ZAN_MEMBER_RESTORE_OWNED_BY_GROUP\n  if (zan::IsMemberBrowser(browser)) {\n    return false;\n  }\n"));
});

test("the continue-session default and single-window profile startup", () => {
  const pref = postImage("chrome/browser/prefs/session_startup_pref.cc");
  assert.ok(pref.includes('#include "chrome/common/pref_names.h"\n#include "chrome/browser/ui/zan/zan_switches.h"\n'));
  assert.ok(pref.includes("SessionStartupPref::Type SessionStartupPref::GetDefaultStartupType() {\n" +
    "  // ZAN_DEFAULT_CONTINUE_SESSION\n  if (zan::IsShellEnabled()) {\n    return SessionStartupPref::LAST;\n  }\n"));
  assert.ok(postImage("chrome/browser/prefs/BUILD.gn").includes(
    '    "//base",\n    # ZAN_PREFS_UTIL_ZAN_SWITCHES\n    "//chrome/browser/ui/zan:zan_switches",\n'));
  const creator = postImage("chrome/browser/ui/startup/startup_browser_creator.cc");
  assert.ok(creator.includes('#include "chrome/browser/ui/startup/startup_browser_creator.h"\n#include "chrome/browser/ui/zan/zan_switches.h"\n'));
  assert.ok(creator.includes("  // ZAN_SINGLE_WINDOW_PROFILE_STARTUP: open only the last used profile; the\n" +
    "  // others load, restoring only their last session, when switched to.\n" +
    "  if (last_opened_profiles.empty() || was_windows_notification_launch ||\n      zan::IsShellEnabled()) {\n"));
});

const overlay = (name) => fs.readFileSync(path.join(root, "engine/overlay/chrome/browser/ui/zan", name), "utf8");
const squash = (text) => text.replace(/\s+/g, " ");
// `text` in the hunk that follows `anchor` (a line the hunk carries, context or added)
const after = (source, anchor) => {
  assert.ok(source.includes(anchor), anchor);
  return source.slice(source.indexOf(anchor));
};
// `first` and `then` both occur in `source`, `first` before `then`
const inOrder = (source, first, then) => {
  const a = source.indexOf(first);
  const b = source.indexOf(then);
  assert.ok(a >= 0, `missing ${first}`);
  assert.ok(b >= 0, `missing ${then}`);
  assert.ok(a < b, `${first} must come before ${then}`);
};

test("inOrder fails when either text is missing or out of order", () => {
  inOrder("a b", "a", "b");
  for (const [first, then] of [["zan::MaybeOpenLinkInPeek(*params)", "b"], ["a", "missing"], ["b", "a"]]) {
    assert.throws(() => inOrder("a b", first, then), assert.AssertionError);
  }
});

test("Peek entry points: link context menu item, NavigateImpl, and Pinned auto-Peek throttle", () => {
  const menu = postImage("chrome/browser/renderer_context_menu/render_view_context_menu.cc");
  const navigator = postImage("chrome/browser/ui/navigator/browser_navigator.cc");
  const throttles = postImage("chrome/browser/chrome_content_browser_client_navigation_throttles.cc");
  // the command id literal is the one the overlay policy owns; the declarations match the overlay and sit before the
  // anonymous namespace
  assert.equal(menu.match(/kZanOpenLinkInPeekCommandId = (\d+);/)[1], overlay("zan_peek_policy.h").match(/kZanOpenLinkInPeekCommandId = (\d+);/)[1]);
  assert.ok(menu.indexOf("}  // namespace zan\n\nnamespace {\n") > 0);
  const entry = overlay("zan_peek_entry_points.h");
  for (const [source, decls] of [[menu, [
    "bool ShouldOfferPeekForLink(content::WebContents* source, const GURL& link_url);",
    "bool OpenLinkInPeek(content::WebContents* source, const GURL& url, const content::Referrer& referrer, const std::optional<url::Origin>& initiator_origin, const gfx::Point& anchor_in_source);",
  ]], [navigator, [
    "bool MaybeOpenLinkInPeek(const NavigateParams& params);",
  ]], [throttles, [
    "void MaybeAddPinnedAutoPeekNavigationThrottle( content::NavigationThrottleRegistry& registry);",
  ]]]) {
    for (const decl of decls) {
      assert.ok(squash(source).includes(decl), decl);
      assert.ok(squash(entry).includes(decl), decl);
    }
  }
  // the item comes right before the protocol handler submenu; the enabled state has its own branch; the command runs
  // before RenderViewContextMenuBase::ExecuteCommand (whose RecordUsedItem() is NOTREACHED for unknown ids); shown
  // items skip the histogram before the submenu check
  assert.match(menu, /u"Open link in Peek"\);\n    \}\n\n    if \(params_\.link_url\.is_valid\(\)\) \{\n      AppendProtocolHandlerSubMenu\(\);/);
  assert.match(menu, /if \(id == zan::kZanOpenLinkInPeekCommandId\) \{\n    return navigation_allowed && IsOpenLinkAllowedByDlp\(params_\.link_url\) &&/);
  const exec = after(menu, "void RenderViewContextMenu::ExecuteCommand(int id, int event_flags) {");
  inOrder(exec, "zan::OpenLinkInPeek(", "RenderViewContextMenuBase::ExecuteCommand(");
  // the link's own position (where the menu was asked for), never the pointer once the menu closed
  assert.match(exec, /CreateReferrer\(params_\.link_url, params_\),\n\s+params_\.frame_origin, gfx::Point\(params_\.x, params_\.y\)\);/);
  const shown = after(menu, "void RenderViewContextMenu::RecordShownItem(int id, bool is_submenu) {");
  inOrder(shown, "kZanOpenLinkInPeekCommandId", "if (is_submenu)");
  inOrder(navigator, "zan::MaybeOpenLinkInPeek(*params)", "if (!params->source_contents && params->browser)");
  assert.match(navigator, /kNewWindow \|\|\s+params->disposition ==\s+ui::mojom::WindowOpenDisposition::kNewForegroundTab\) &&\s+zan::MaybeOpenLinkInPeek\(\*params\)\) \{\s+return nullptr;/);
  assert.match(throttles, /#if !BUILDFLAG\(IS_ANDROID\)[\s\S]*DevToolsNavigationThrottle::MaybeCreateAndAdd\(registry\);\s+zan::MaybeAddPinnedAutoPeekNavigationThrottle\(registry\);\s+#endif/);
  const wci = postImage("content/browser/web_contents/web_contents_impl.cc");
  assert.ok(wci.includes('#include "content/public/browser/zan_created_window_info.h"'));
  inOrder(wci, "zan::SetCreatedWindowInfo(", "delegate_->AddNewContents(");
  inOrder(wci, "delegate_->AddNewContents(", "RemoveUserData(zan::CreatedWindowInfo::kUserDataKey)");
  const impl = overlay("zan_peek_entry_points.cc");
  inOrder(impl, "arm->Claim(nav,", "peek->Open(params.url,");
  inOrder(impl, "arm->ClaimPinnedAutoPeek(nav,", "peek->Open(params.url,");
  assert.ok(impl.includes("handle->WasInitiatedByLinkClick()"));
  assert.ok(impl.includes("handle->GetInitiatorFrameToken()"));
  assert.doesNotMatch(impl, /WillRedirectRequest\s*\(/);
  assert.doesNotMatch(impl, /PostTask|DownloadUrlParameters/);
});

test("Peek leaves native downloads and renderer IPC unchanged", () => {
  const patch = fs.readFileSync(path.join(root, "engine/patches/0007-peek-entry-points.patch"), "utf8");
  assert.equal(patch.match(/^diff --git /gm).length, 3);
  for (const target of [
    "chrome/browser/download/chrome_download_manager_delegate.cc",
    "components/download/public/common/download_url_parameters.h",
    "content/browser/renderer_host/render_frame_host_impl.cc",
    "third_party/blink/public/mojom/frame/frame.mojom",
    "third_party/blink/renderer/core/frame/local_frame.cc",
    "third_party/blink/renderer/core/loader/frame_loader.cc",
    "third_party/blink/renderer/platform/loader/fetch/resource_request.h",
  ]) {
    assert.ok(!manifest.upstreamPatches.includes(target), target);
  }
});

// The page context menu (G27c): the Invar seam and Google-only filter in the Views menu, the filter in the Cocoa one.

test("the Views page menu: Invar seam on Windows, Google-only filter on every Views platform", () => {
  const views = postImage("chrome/browser/ui/views/renderer_context_menu/render_view_context_menu_views.cc");
  // Declarations match the overlay; the filter's sit outside the Windows-only part.
  const decls = views.slice(views.indexOf("namespace zan {"), views.indexOf("}  // namespace zan"));
  for (const [decl, file] of [
    ["void HideGoogleOnlyPageContextMenuItems(ui::SimpleMenuModel* menu_model);", "zan_context_menu_filter.h"],
    ["std::unique_ptr<ToolkitDelegateViews> CreateInvarContextMenuToolkitDelegate();", "zan_context_menu_delegate.h"],
    ["bool MaybeRunInvarContextMenu(RenderViewContextMenuBase::ToolkitDelegate* delegate, views::Widget* parent, const gfx::Point& screen_point, ui::SimpleMenuModel* model, content::WebContents* source);", "zan_context_menu_delegate.h"],
    ["std::optional<gfx::Rect> GetInvarContextMenuBounds( RenderViewContextMenuBase::ToolkitDelegate* delegate);", "zan_context_menu_delegate.h"],
  ]) {
    assert.ok(squash(decls).includes(decl), decl);
    assert.ok(squash(overlay(file)).includes(decl), `${file}: ${decl}`);
  }
  assert.ok(decls.indexOf("bool IsShellEnabled();") < decls.indexOf("#if BUILDFLAG(IS_WIN)"));
  assert.ok(decls.indexOf("HideGoogleOnlyPageContextMenuItems") < decls.indexOf("#if BUILDFLAG(IS_WIN)"));
  assert.ok(decls.indexOf("#if BUILDFLAG(IS_WIN)") < decls.indexOf("CreateInvarContextMenuToolkitDelegate"));
  assert.equal(views.split("#if BUILDFLAG(IS_WIN)").length - 1, 4);
  assert.equal(views.split("zan::").length - 1, 6);

  // The Zan delegate is Windows-only; the native one stays the default.
  assert.ok(views.includes("      bidi_submenu_model_(this) {\n#if BUILDFLAG(IS_WIN)\n  if (zan::IsShellEnabled()) {\n" +
    "    set_toolkit_delegate(zan::CreateInvarContextMenuToolkitDelegate());\n    return;\n  }\n#endif\n" +
    "  set_toolkit_delegate(std::make_unique<ToolkitDelegateViews>());\n"));
  // Invar first, the native RunMenuAt as the fallback.
  assert.ok(views.includes("  if (zan::MaybeRunInvarContextMenu(toolkit_delegate(), parent, point,\n" +
    "                                    &menu_model_, GetWebContents())) {\n    return;\n  }\n#endif\n" +
    "  static_cast<ToolkitDelegateViews*>(toolkit_delegate())\n      ->RunMenuAt(parent, point, type);\n"));
  // The filter (not Windows-only) and the native rebuild come before the empty check and RunMenuAt.
  const hide = views.indexOf("  if (zan::IsShellEnabled()) {\n    zan::HideGoogleOnlyPageContextMenuItems(&menu_model_);\n" +
    "    toolkit_delegate()->RebuildMenu();\n  }\n\n  // Don't show empty menus.\n");
  assert.ok(hide > 0);
  assert.ok(!views.slice(views.lastIndexOf("\n\n", hide), hide).includes("#if"));
  // When Invar took the menu, observers hear its bounds and the native menu_view() is never read.
  assert.ok(views.includes("  RunMenuAt(top_level_widget, screen_point, params().source_type);\n\n#if BUILDFLAG(IS_WIN)\n" +
    "  // The Invar menu took it: no native MenuItemView to observe.\n  if (std::optional<gfx::Rect> zan_bounds =\n" +
    "          zan::GetInvarContextMenuBounds(toolkit_delegate())) {\n    for (auto& observer : observers_) {\n" +
    "      observer.OnContextMenuShown(params_, *zan_bounds);\n    }\n    return;\n  }\n#endif\n\n" +
    "  auto* submenu_view = static_cast<ToolkitDelegateViews*>(toolkit_delegate())\n"));
});

test("the Cocoa page menu hides the Google-only items before Show() builds the NSMenu", () => {
  const mac = postImage("chrome/browser/ui/cocoa/renderer_context_menu/render_view_context_menu_mac_cocoa.mm");
  const decl = "void HideGoogleOnlyPageContextMenuItems(ui::SimpleMenuModel* menu_model);";
  assert.ok(mac.includes(decl) && overlay("zan_context_menu_filter.h").includes(decl));
  assert.ok(mac.includes("namespace zan {\nbool IsShellEnabled();\n" + decl + "\n}  // namespace zan\n\nnamespace {\n"));
  // After the headless early return, before the NSMenu controller is made (the .mm diff carries -U5 for this).
  assert.ok(mac.includes("  if (!widget || headless::IsHeadlessMode()) {\n    return;\n  }\n\n" +
    "  if (zan::IsShellEnabled()) {\n    zan::HideGoogleOnlyPageContextMenuItems(&menu_model_);\n  }\n\n" +
    "  menu_controller_delegate_ = [[MenuControllerCocoaDelegateImpl alloc]\n"));
});

test("native toast routing: intercepts non-actionable toasts before currently_showing_toast_id_ and anchors fallback over web contents", () => {
  const toast = postImage("chrome/browser/ui/toasts/toast_controller.cc");
  assert.ok(toast.includes('#include "base/strings/utf_string_conversions.h"\n'));

  const decls = toast.slice(toast.indexOf("namespace zan {"), toast.indexOf("}  // namespace zan"));
  for (const [decl, file] of [
    ["bool IsShellEnabled();", "zan_switches.h"],
    ["bool IsViewsToolbarHiddenForBrowser(const BrowserWindowInterface* browser);", "zan_hooks.h"],
    ["bool MaybeShowZanToastForBrowser(const BrowserWindowInterface* browser, const std::string& message);", "zan_hooks.h"],
  ]) {
    assert.ok(squash(decls).includes(decl), decl);
    assert.ok(squash(overlay(file)).includes(decl), `${file}: ${decl}`);
  }

  // Fallback actionable toasts render over web contents whenever the Views toolbar is hidden.
  const over = after(toast, "bool ToastController::ShouldRenderToastOverWebContents() {");
  inOrder(
    over,
    "if (zan::IsShellEnabled() && browser_window_interface_ &&\n      zan::IsViewsToolbarHiddenForBrowser(browser_window_interface_.get())) {\n    return true;\n  }",
    "BrowserWindowFullscreenController::From(",
  );

  // Non-actionable, non-throbber toasts route to ZanToastWidget BEFORE currently_showing_toast_id_ is set,
  // and run params.toast_close_callback.RunAndReset() before returning so IsShowingToast() stays false.
  const show = after(toast, "const bool is_actionable =");
  assert.ok(show.includes(
    "const bool can_route_to_zan =\n      !is_actionable && !current_toast_spec->is_actionable() &&\n      !current_toast_spec->has_throbber();",
  ));
  inOrder(show, "if (can_route_to_zan && zan::IsShellEnabled() && browser_window_interface_)", "currently_showing_toast_id_ = params.toast_id;");
  inOrder(show, "zan::MaybeShowZanToastForBrowser(browser_window_interface_.get(),", "params.toast_close_callback.RunAndReset();");
  inOrder(show, "params.toast_close_callback.RunAndReset();", "return;");
  inOrder(show, "return;", "currently_showing_toast_id_ = params.toast_id;");
});

for (const page of ["settings", "extensions", "history", "downloads"]) {
  test(`chrome://${page} reload waits for its entry module before painting`, () => {
    // Blink stops registering render blockers once the body exists. A module
    // in the head still runs after parsing, with its custom element present.
    const html = postImage(`chrome/browser/resources/${page}/${page}.html`);
    const modules = (html.match(/<script\b[^>]*>/g) ?? []).filter(tag => tag.includes(`src="${page}.js"`));
    assert.equal(modules.length, 1);
    const [entry] = modules;
    assert.match(entry, /\stype="module"/);
    assert.match(entry, /\sblocking="render"/);
    assert.doesNotMatch(entry, /\sasync\b/);
    inOrder(html, entry, "</head>");
    inOrder(html, "</head>", "<body");
  });
}

test("Zan shuts off AIM and rejects suppressed WebUI before creation or display", () => {
  const ui = "chrome/browser/ui/";
  const views = ui + "views/omnibox/";
  const base = postImage(views + "omnibox_popup_presenter_base.cc");
  const aim = postImage(views + "omnibox_popup_aim_presenter.cc");
  const bar = postImage(ui + "views/location_bar/location_bar_view.cc");
  assert.match(postImage(views + "omnibox_popup_view_views.cc"),
    /const bool should_be_open =\s+\(!location_bar_view_ \|\|\s+!zan::IsViewsToolbarHiddenForBrowser\(location_bar_view_->GetBrowser\(\)\)\) &&/);
  assert.match(postImage(ui + "omnibox/omnibox_next_features.cc"),
    /IsAimPopupFeatureEnabled\(\) \{\s+return !zan::IsShellEnabled\(\) &&/);
  assert.match(bar, /CreateOmniboxPopupAimPresenterIfEligible\(\) \{\s+if \(zan::IsShellEnabled\(\)\) \{\s+return false;/);
  assert.match(aim, /::CreateWebUIContent\([^)]*\) \{\s+if \(ShouldSuppressZanPopup\(\)\) \{\s+return nullptr;/);
  assert.match(base, /::AdoptWebUIContents\([^)]*\) \{\s+if \(ShouldSuppressZanPopup\(\)\) \{\s+return nullptr;/);
  const full = postImage(views + "omnibox_popup_full_presenter.cc");
  for (const source of [base, aim, full]) {
    assert.match(source, /::Show\(\) \{\s+if \(ShouldSuppressZanPopup\(\)\) \{\s+return;/);
  }
  assert.match(base, /::GetOrCreateWebUIContent\(CreationReason reason\) \{\s+if \(ShouldSuppressZanPopup\(\)\) \{\s+return nullptr;/);
  const widget = after(base, "void OmniboxPopupPresenterBase::ShowWidget(");
  inOrder(widget, "if (ShouldSuppressZanPopup())", "Hide();");
  inOrder(widget, "Hide();", "if (weak_this && controller() &&");
  inOrder(widget, "popup_state() == GetSharedPopupKind()", "SetPopupState(OmniboxPopupState::kNone)");
  inOrder(widget, "SetPopupState(OmniboxPopupState::kNone)", "is_open_ = true;");
  const closing = after(bar, "switch (old_state)");
  for (const close of ["omnibox_popup_view_->UpdatePopupAppearance();",
                       "popup_host()->Hide();", "omnibox_popup_aim_presenter_->Hide();"]) {
    inOrder(closing, close, "RejectPopupState(new_state);");
  }
  inOrder(closing, "RejectPopupState(new_state);", "switch (new_state)");
  assert.match(closing, /RejectPopupState\(new_state\);\s+return;/);
  assert.match(postImage(views + "omnibox_popup_view_webui.cc"),
    /popup_host_->Show\(\);\s+if \(!popup_host_->GetWebUIContent\(\)\) \{\s+return;/);
  for (const method of ["FocusLocation", "FocusSearch", "ShowContextMenu", "OpenContextMenu"]) {
    const body = bar.split("LocationBarView::" + method + "(")[1];
    assert.match(body, /^[^{]*\{\s+if \(zan::IsViewsToolbarHiddenForBrowser\(browser_\)\)/);
  }
});

test("Cmd/Ctrl+K and Ctrl+E are not hijacked as search accelerators", () => {
  const cmdPatch = fs.readFileSync(
    path.join(root, "engine/patches/0003-commands.patch"),
    "utf8",
  );
  assert.doesNotMatch(cmdPatch, /kVK_ANSI_K/);
  assert.doesNotMatch(cmdPatch, /ZAN_MAC_CMD_K_SHORTCUT/);
  const view = postImage("chrome/browser/ui/views/frame/browser_view.cc");
  const pre = view.split("ZAN_WAVE5_PREHANDLE_KBD")[1].split("browser_widget_->PreHandleKeyboardEvent")[0];
  assert.doesNotMatch(pre, /ui::VKEY_K/);
  assert.doesNotMatch(pre, /ui::VKEY_E/);
  assert.doesNotMatch(pre, /IDC_FOCUS_SEARCH/);
  assert.match(pre, /ui::VKEY_C[\s\S]*?zan_cmd = IDC_COPY_URL;/);
  assert.match(pre, /!keyboard_locked && !IsRunningInForcedAppMode\(\)/);
  assert.match(pre, /zan::TryHandleBrowserShortcut\(browser_, zan_cmd\)/);
  assert.match(view, /if \(include_toolbar\) \{\s+panes->push_back/);
});

test("Little Zan routes only external launches, before opening or restoring tabs", () => {
  const mac = postImage("chrome/browser/app_controller_mac.mm");
  inOrder(mac, "MaybeForceOffTheRecordMode", "if (zan::RouteLittleZanExternalLinks(");
  inOrder(mac, "if (zan::RouteLittleZanExternalLinks(", "FindTabbedBrowser");
  assert.match(mac, /RouteLittleZanExternalLinks\(\s+profile, tabs, \*base::CommandLine::ForCurrentProcess\(\)/);
  const win = postImage("chrome/browser/ui/startup/startup_browser_creator_impl.cc");
  inOrder(win, "RouteLittleZanExternalLinks(profile_, tabs,", "tabs = provider.GetPreferencesTabs(");
  assert.match(win, /if \(result.launch_result == LaunchResult::kWithGivenUrls && tabs.empty\(\)\)/);
  assert.match(win, /process_startup == chrome::startup::IsProcessStartup::kNo \|\|\s+is_post_crash_launch/);
  for (const flag of ["kKioskMode", "kTestType", "kEnableAutomation", "kRemoteDebuggingPort", "kRemoteDebuggingPipe"]) {
    assert.ok(overlay("zan_little_zan.cc").includes("switches::" + flag));
  }
  inOrder(win, "LaunchResult::kNormally : LaunchResult::kWithGivenUrls", "RouteLittleZanExternalLinks(profile_, tabs,");
  assert.match(win, /kWithGivenUrls && tabs\.empty\(\)\) \{\s+return;/);
  const host = overlay("zan_little_zan.cc");
  assert.match(host, /tab\.is_untrusted_launch/);
  // (a link from outside says so: it alone may hold the front while Zan starts)
  assert.match(host, /return Open\(profile, tab.url, content::Referrer\(\), std::nullopt,\s+\/\*from_outside=\*\/true\);/);
  assert.match(host, /bool OpenLittleZan\([\s\S]*?return Open\(profile, url, referrer, initiator_origin,\s+\/\*from_outside=\*\/false\);/);
  assert.ok(postImage("chrome/browser/ui/tabs/tab_strip_prefs.cc").includes(
      'RegisterBooleanPref("zan.little_zan_external_links", false)'));
  const sidebar = overlay("zan_invar_sidebar.cc");
  assert.match(sidebar, /method == "setPref"[\s\S]*?\*key != kLittleZanExternalLinks[\s\S]*?SetBoolean\(kLittleZanExternalLinks,/);
  assert.match(sidebar, /snap.Set\("littleZanExternalLinks",/);
});

test("the Library section last shown is a Profile pref the sidebar keeps and sends back", () => {
  assert.ok(postImage("chrome/browser/ui/tabs/tab_strip_prefs.cc").includes(
      'RegisterStringPref("zan.library_section", "downloads")'));
  assert.match(overlay("zan_sidebar_mode_policy.h"), /kLibrarySectionPref\[\] = "zan.library_section"/);
  const sidebar = overlay("zan_invar_sidebar.cc");
  assert.match(sidebar, /method == "setLibrarySection"[\s\S]*?!IsLibrarySectionName\(\*name\)[\s\S]*?SetString\(kLibrarySectionPref, \*name\)/);
  assert.match(sidebar, /snap.Set\("librarySection",[\s\S]*?LibrarySectionOrDefault\(/);
});

test("Little Zan uses the page menu and transfers the original page into its Space", () => {
  const menu = postImage("chrome/browser/renderer_context_menu/render_view_context_menu.cc");
  const id = /kLittleZanCommandId = (\d+);/;
  assert.equal(menu.match(id)[1], overlay("zan_little_zan_policy.h").match(id)[1]);
  inOrder(menu, 'u"Open with Little Zan"', 'u"Open link in Peek"');
  assert.match(menu, /kLittleZanCommandId\) \{\s+return navigation_allowed && IsOpenLinkAllowedByDlp/);
  const exec = after(menu, "void RenderViewContextMenu::ExecuteCommand");
  inOrder(exec, "zan::OpenLittleZan(", "RenderViewContextMenuBase::ExecuteCommand(");
  assert.match(exec, /OpenLittleZan\([\s\S]*?CreateReferrer\(params_.link_url, params_\),\s+params_.frame_origin/);
  const host = overlay("zan_little_zan.cc");
  assert.match(host, /"little_zan_bar"/);
  assert.doesNotMatch(host, /params.parent =|OnPaint\(/);
  const promote = after(host, "bool Promote(");
  inOrder(promote, "PrepareLittleZanTarget", "page_->SetWebContents(nullptr)");
  inOrder(promote, "contents_->SetDelegate(nullptr)", "AppendWebContents(std::move(contents_)");
  inOrder(promote, "AppendWebContents(std::move(contents_)", "GetWindow()->Activate()");
  for (const field of ["url", "host", "title", "loading", "dark", "isMac",
    "leadingCaptionInset", "trailingCaptionInset", "profileName", "targetSpaceId", "spaces"]) {
    assert.ok(host.includes(`"${field}"`), field);
  }
});

test("Little Zan shares its 41 DIP bar with the native macOS window controls", () => {
  const host = overlay("zan_little_zan.cc");
  const mac = overlay("zan_little_zan_mac.mm");
  inOrder(host, "CreateLittleZanNativeWidget", "widget_->Init(");
  assert.ok(overlay("zan_little_zan_policy.h").includes("kLittleZanBarHeight = 41"));
  assert.ok(host.includes("std::min(kLittleZanBarHeight, bounds.height())"));
  assert.ok(host.includes('snap.Set("leadingCaptionInset", insets_.first)'));
  assert.ok(host.includes('snap.Set("trailingCaptionInset", insets_.second)'));
  assert.match(host, /OnViewBoundsChanged[^{}]*\{ Layout\(\);/);
  assert.match(host, /if \(previous != insets_\) \{\s+Push\(\);/);
  assert.match(mac, /windowTitlebarLayoutDirection[\s\S]*LittleZanInsets\([\s\S]*right\);/);
  assert.match(mac, /prePerformKeyEquivalent[\s\S]*ProcessAccelerator[\s\S]*kHandled/);
  // Cmd+[ / Cmd+] move through this window's own history (never the History menu's browser window).
  // Cmd+R / Cmd+Shift+R reload this window (never the View menu's browser window).
  for (const fragment of ['isEqual:@"["] ? ui::VKEY_OEM_4', 'isEqual:@"]"] ? ui::VKEY_OEM_6',
       'isEqual:@"r"] ? ui::VKEY_R', 'NSEventModifierFlagCommand | NSEventModifierFlagShift']) {
    assert.ok(mac.includes(fragment), fragment);
  }
  for (const fragment of ["ui::Accelerator(ui::VKEY_OEM_4, kCommand)", "ui::Accelerator(ui::VKEY_OEM_6, kCommand)",
       "ui::Accelerator(ui::VKEY_R, kCommand)", "ui::Accelerator(ui::VKEY_R, kCommand | ui::EF_SHIFT_DOWN)",
       "views::UnhandledKeyboardEventHandler unhandled_keyboard_event_handler_;",
       "unhandled_keyboard_event_handler_.HandleKeyboardEvent(",
       "LittleZanReloadFor(", "ReloadPage(",
       'snap.Set("canGoBack", contents_->GetController().CanGoBack())',
       'snap.Set("canGoForward", contents_->GetController().CanGoForward())',
       'ok = GoHistory(method == "goBack" ? -1 : 1)', "LittleZanHistoryStep(key.key_code())"]) {
    assert.ok(host.includes(fragment), fragment);
  }
  for (const fragment of ["WindowClass::kBrowser", "NSWindowStyleMaskFullSizeContentView",
       "titlebar_appears_transparent = true", "window_title_hidden = true",
       "*height = kLittleZanBarHeight", "standardWindowButton:type"]) {
    assert.ok(mac.includes(fragment), fragment);
  }
});

test("Little Zan registers the mounted surface and raises its menu over the renderer", () => {
  const host = squash(overlay("zan_little_zan.cc"));
  inOrder(host, "AttachInvarNativeViewPlatform(bar_, NativeBar(), false, SurfaceKey())",
          "RegisterSurface(SurfaceKey(), widget_.get())");
  inOrder(host, "UnregisterSurface(SurfaceKey())", "DetachInvarNativeViewPlatform(");
  assert.match(host, /ZanWinVsyncPump::Get\(\)->Kick\(SurfaceKey\(\)\)/);
  for (const name of ["Layout", "Push", "Handle"]) {
    const body = after(overlay("zan_little_zan.cc"), "void " + name + "(");
    assert.match(body.slice(0, body.indexOf("\n  }")), /Kick\(\);/);
  }
  assert.ok(host.includes("0, 0, overlay_open, false, /*force_raise=*/overlay_open"));
  assert.doesNotMatch(host, /kForceNative|ZAN_INVAR_EMBED_NON_ACTIVATING/);
  for (const required of ["GetClientAreaInsets", "GetDwmFrameInsetsInPixels",
      "HTCAPTION", "new LittleZanFrame"]) {
    assert.ok(host.includes(required), required);
  }
  assert.match(squash(overlay("zan_invar_view_win.cc")),
      /if \(caption_width\) \{[^}]*CombineRgn\(top_half, top_half, clip, RGN_DIFF\)/);
});

test("Windows Little Zan draws its own window buttons: the whole top row is the bar's", () => {
  const raw = overlay("zan_little_zan.cc");
  const host = squash(raw);
  const policy = overlay("zan_little_zan_policy.h");
  // DWM keeps a 1 px top frame (corners, shadow, top edge), never the bar's row to draw or hit-test buttons in.
  assert.ok(policy.includes("kLittleZanDwmTopInset = 1;"));
  assert.match(host, /GetDwmFrameInsetsInPixels\(gfx::Insets\* insets\) const override \{ .*?\*insets = gfx::Insets::TLBR\(LittleZanWinDwmTopInset\(IsFullscreen\(\)\), 0, 0, 0\);/);
  // No hole for DWM's buttons: Windows keeps insets_ {0, 0}, so the bar covers its whole row (RGN_AND).
  assert.doesNotMatch(raw, /DWMWA_CAPTION_BUTTON_BOUNDS|DwmGetWindowAttribute|<dwmapi\.h>/);
  const layout = after(raw, "  void Layout() {");
  assert.match(layout.slice(0, layout.indexOf("\n  }")), /#if BUILDFLAG\(IS_MAC\)\s+insets_ = LittleZanCaptionInsets\(widget_.get\(\)\);\s+#endif/);
  assert.ok(host.includes("insets_.second, kLittleZanBarHeight)"));
  // Its least width holds the three buttons and the capsule; the window keeps its size controls.
  assert.match(host, /#if BUILDFLAG\(IS_WIN\) .*?root->SetPreferredSize\(gfx::Size\(kLittleZanMinWidth, kLittleZanBarHeight\)\);/);
  assert.ok(host.includes("SetHasWindowSizeControls(true)"));
  // The snapshot tells the bar to draw them (Windows only; an older host says nothing: none drawn), and the window's state.
  for (const fragment of ['snap.Set("winCaptionButtons", !!BUILDFLAG(IS_WIN))', 'maximized_ = widget_->IsMaximized();',
       'snap.Set("maximized", maximized_)', 'snap.Set("windowActive", active_)']) {
    assert.ok(host.includes(fragment), fragment);
  }
  // Told again as the window is maximized or restored (any way) and as it gains or loses the keys.
  const bounds = after(raw, "  void OnWidgetBoundsChanged(");
  assert.match(bounds.slice(0, bounds.indexOf("\n  }")), /if \(maximized_ != widget_->IsMaximized\(\)\) \{\s+Push\(\);/);
  const activation = after(raw, "  void OnWidgetActivationChanged(");
  assert.match(activation.slice(0, activation.indexOf("\n  }")), /active_ = active;[\s\S]*\n    Push\(\);$/);
  // minimize / toggleMaximize act after the reply; Minimize asks no focus of a window put away.
  const handle = after(raw, "  void Handle(");
  assert.ok(host.includes("owner_->invoke_reply()(surface_, request, ok"));
  inOrder(handle, "ReplyIfCurrent(mount_gen, sid, request, ok)", "LittleZanWindowActFor(method, widget_->IsMaximized())");
  assert.match(handle, /act == LittleZanWindowAct::kMaximize\) \{\s+widget_->Maximize\(\);\s+\} else if \(ok && act == LittleZanWindowAct::kRestore\) \{\s+widget_->Restore\(\);/);
  assert.match(handle, /act == LittleZanWindowAct::kMinimize\) \{\s+(\/\/[^\n]*\s+)*widget_->Minimize\(\);\s+\} else if \(ok && contents_ && widget_->IsActive\(\)/);
});

test("Little Zan handles bar focus and reuses hidden Route D members", () => {
  const host = squash(overlay("zan_little_zan.cc"));
  assert.ok(host.includes("&Invoke, nullptr, &UnhandledKey"));
  assert.ok(host.includes('params->FindInt("height")'));
  assert.match(host, /open && widget_->IsActive\(\)\) \{ FocusInvarNativeViewPlatform/);
  assert.match(host, /widget_->IsActive\(\) && !OverlayOpen\(\) && .*?keepBarFocus.*?page_->RequestFocus/);
  assert.equal(host.match(/\+\+menu_close_seq_/g).length, 6);
  const sidebar = after(overlay("zan_invar_sidebar.cc"), "BrowserWindowInterface* LittleZanHost(");
  inOrder(sidebar, "GetSurvivingMembers()", "CreateBrowserWindow(");
  inOrder(sidebar, "group->ShowProfile(profile, GURL())", "SaveWindowSpace(active, space_id)");
  assert.match(sidebar, /member.first == profile && !member.second->IsDeleteScheduled/);
});

test("Little Zan attaches PermissionRequestManager and delegates media permissions", () => {
  const host = squash(overlay("zan_little_zan.cc"));
  const standalone = squash(overlay("zan_standalone_web_contents_host.cc"));
  const peek = squash(overlay("zan_peek_widget.cc"));
  const build = overlay("BUILD.gn");
  inOrder(host, "page_->SetWebContents(contents_.get())",
          "standalone_host_.Attach(");
  inOrder(standalone,
          "ExternalProtocolObserver",
          "WebContentsModalDialogManager::CreateForWebContents(",
          "PageSpecificContentSettings::CreateForWebContents(",
          "permissions::PermissionRequestManager::CreateForWebContents(");
  assert.ok(host.includes("standalone_host_.DetachForPromoteOrDestroy("));
  assert.ok(peek.includes("ZanStandaloneWebContentsHost"));
  assert.ok(peek.includes("standalone_host_->DetachForPromoteOrDestroy("));
  assert.ok(standalone.includes("ShouldResetStandalonePermissionRequestManagerOnDetach("));
  assert.ok(standalone.includes("ResolveStandalonePermissionManagerOwnershipOnAttach("));
  assert.ok(standalone.includes("prm->has_pending_requests()"));
  assert.ok(host.includes("install_static::GetBaseAppId()"));
  assert.ok(host.includes("host->ApplyTaskbarIdentity()"));
  assert.ok(!host.includes("host->GetHWND()"));
  assert.ok(host.includes("ui::win::ClearWindowPropertyStore("));
  assert.ok(standalone.includes("void ZanStandaloneWebContentsHost::WebContentsDestroyed()"));
  assert.ok(!standalone.includes("source->GetPrimaryMainFrame()->GetLastCommittedOrigin()"));
  assert.ok(host.includes("void RequestMediaAccessPermission("));
  assert.ok(host.includes("MediaCaptureDevicesDispatcher::GetInstance()->ProcessMediaAccessRequest("));
  assert.ok(host.includes("bool CheckMediaAccessPermission("));
  assert.ok(host.includes("permissions->UpdateAnchor()"));
  assert.ok(build.includes('"//chrome/browser/content_settings"'));
  assert.ok(build.includes('"//components/permissions"'));
});

test("standalone WebContents host auto-closes empty Little Zan and Peek windows on initial direct download", () => {
  const header = squash(overlay("zan_standalone_web_contents_host.h"));
  const standalone = squash(overlay("zan_standalone_web_contents_host.cc"));
  const littleZan = squash(overlay("zan_little_zan.cc"));
  const peek = squash(overlay("zan_peek_widget.cc"));

  // Header declares both DownloadManager::Observer and DownloadItem::Observer
  // plus scoped observations and WeakPtrFactory for async close.
  assert.ok(header.includes("public content::DownloadManager::Observer"));
  assert.ok(header.includes("public download::DownloadItem::Observer"));
  assert.ok(header.includes("download_manager_observation_{this}"));
  assert.ok(header.includes("download_item_observations_{this}"));
  assert.ok(header.includes("base::WeakPtrFactory<ZanStandaloneWebContentsHost> weak_ptr_factory_{this}"));

  // Attach observes Profile's DownloadManager; same-WebContents Attach fast
  // path, DidStartNavigation (primary main-frame cross-document),
  // DidFinishNavigation (arms only when active nav finishes as uncommitted
  // download), DetachForPromoteOrDestroy, and ManagerGoingDown keep
  // active_primary_main_frame_nav_id_, download_auto_close_armed_, and
  // main_frame_nav_generation_ synchronized.
  assert.ok(header.includes("void DidStartNavigation( content::NavigationHandle* navigation_handle) override;"));
  assert.ok(header.includes("void DidFinishNavigation( content::NavigationHandle* navigation_handle) override;"));
  assert.ok(header.includes("bool download_auto_close_armed_ = false;"));
  assert.ok(header.includes("std::optional<int64_t> active_primary_main_frame_nav_id_;"));
  assert.ok(header.includes("uint64_t main_frame_nav_generation_ = 0;"));
  assert.ok(standalone.includes("download_manager_observation_.Observe(download_manager)"));

  const attachFastPath = after(standalone, "void ZanStandaloneWebContentsHost::Attach(").split("const bool same_wc =")[0];
  inOrder(
    attachFastPath,
    "active_primary_main_frame_nav_id_.reset();",
    "download_auto_close_armed_ = false;",
  );
  inOrder(
    attachFastPath,
    "++main_frame_nav_generation_;",
    "InvalidatePendingDownloadAutoClose();",
  );

  const didStartNav = after(standalone, "void ZanStandaloneWebContentsHost::DidStartNavigation(");
  assert.ok(didStartNav.includes("ShouldInvalidateStandaloneDownloadAutoCloseOnNavigation("));
  assert.ok(didStartNav.includes("navigation_handle->IsInPrimaryMainFrame()"));
  assert.ok(didStartNav.includes("navigation_handle->IsSameDocument()"));
  inOrder(
    didStartNav,
    "active_primary_main_frame_nav_id_ = navigation_handle->GetNavigationId();",
    "download_auto_close_armed_ = false;",
  );
  inOrder(
    didStartNav,
    "++main_frame_nav_generation_;",
    "InvalidatePendingDownloadAutoClose();",
  );

  const didFinishNav = after(standalone, "void ZanStandaloneWebContentsHost::DidFinishNavigation(");
  assert.ok(didFinishNav.includes("navigation_handle->GetNavigationId()"));
  assert.ok(didFinishNav.includes("navigation_handle->IsDownload()"));
  assert.ok(didFinishNav.includes("navigation_handle->HasCommitted()"));
  assert.ok(didFinishNav.includes("ShouldArmStandaloneDownloadAutoCloseOnNavigationFinish("));
  inOrder(
    didFinishNav,
    "active_primary_main_frame_nav_id_.has_value()",
    "download_auto_close_armed_ =",
  );

  const invalidate = after(standalone, "void ZanStandaloneWebContentsHost::InvalidatePendingDownloadAutoClose()");
  inOrder(
    invalidate,
    "weak_ptr_factory_.InvalidateWeakPtrs();",
    "download_close_scheduled_ = false;",
  );
  inOrder(
    invalidate,
    "download_close_scheduled_ = false;",
    "download_item_observations_.RemoveAllObservations();",
  );

  const detach = after(standalone, "void ZanStandaloneWebContentsHost::DetachForPromoteOrDestroy(");
  inOrder(
    detach,
    "active_primary_main_frame_nav_id_.reset();",
    "download_auto_close_armed_ = false;",
  );
  inOrder(
    detach,
    "++main_frame_nav_generation_;",
    "InvalidatePendingDownloadAutoClose();",
  );
  inOrder(
    detach,
    "InvalidatePendingDownloadAutoClose();",
    "download_manager_observation_.Reset();",
  );
  const goingDown = after(standalone, "void ZanStandaloneWebContentsHost::ManagerGoingDown(");
  inOrder(
    goingDown,
    "active_primary_main_frame_nav_id_.reset();",
    "download_auto_close_armed_ = false;",
  );
  inOrder(
    goingDown,
    "++main_frame_nav_generation_;",
    "InvalidatePendingDownloadAutoClose();",
  );
  inOrder(
    goingDown,
    "InvalidatePendingDownloadAutoClose();",
    "download_manager_observation_.Reset();",
  );

  // Download attribution, Chromium DownloadUIController decision parity, and
  // async PostTask -> CloseIfStillEmptyForDownload(expected_generation) -> web_contents_->Close().
  assert.ok(standalone.includes("content::DownloadItemUtils::GetWebContents(item) == web_contents_.get()"));
  assert.ok(standalone.includes("ShouldObserveStandaloneDownloadItem("));
  assert.ok(standalone.includes("ShouldAutoCloseStandaloneOnDownload("));
  assert.ok(standalone.includes("download::DOWNLOAD_INTERRUPT_REASON_FILE_BLOCKED"));
  assert.ok(standalone.includes("download::DownloadItem::InsecureDownloadStatus::SILENT_BLOCK"));
  assert.ok(standalone.includes("web_contents_->GetController().IsInitialNavigation()"));
  const maybeClose = after(standalone, "void ZanStandaloneWebContentsHost::MaybeAutoCloseForDownload(");
  inOrder(
    maybeClose,
    "download_close_scheduled_ = true;",
    "base::SequencedTaskRunner::GetCurrentDefault()->PostTask(",
  );
  assert.ok(maybeClose.includes("&ZanStandaloneWebContentsHost::CloseIfStillEmptyForDownload"));
  assert.ok(maybeClose.includes("weak_ptr_factory_.GetWeakPtr(), expected_generation"));
  const asyncClose = after(standalone, "void ZanStandaloneWebContentsHost::CloseIfStillEmptyForDownload(");
  inOrder(
    asyncClose,
    "!download_auto_close_armed_",
    "web_contents_->Close();",
  );
  inOrder(
    asyncClose,
    "expected_generation != main_frame_nav_generation_",
    "web_contents_->Close();",
  );
  inOrder(
    asyncClose,
    "web_contents_->GetController().IsInitialNavigation()",
    "web_contents_->Close();",
  );

  // Both Little Zan and Peek route WebContents::Close() to closing their widget.
  assert.ok(littleZan.includes("void CloseContents(content::WebContents*) override { widget_->Close(); }"));
  assert.ok(peek.includes("void ZanPeekWidget::CloseContents(content::WebContents* source) { if (source == contents_.get()) { Close(); } }"));
});

test("sidebar overlay declares its Chromium header dependencies", () => {
  const h = overlay("zan_invar_sidebar.h");
  for (const include of ["base/memory/raw_ptr_exclusion.h", "chrome/browser/ui/zan/zan_hooks.h"]) {
    assert.ok(h.includes(`#include "${include}"`));
  }
  assert.match(h, /namespace views \{[^}]*class View;/);
});

test("sidebar drag target remains an opaque registry key", () => {
  assert.match(overlay("zan_invar_sidebar.h"), /RAW_PTR_EXCLUSION const BrowserWindowInterface\* drop_target_browser\s*=\s*nullptr;/);
  assert.doesNotMatch(overlay("zan_invar_sidebar.cc"), /drop_target_browser\s*->/);
});

test("the M160 layout hook synchronizes normal window geometry", () => {
  const view = postImage("chrome/browser/ui/views/frame/multi_contents_view.cc");
  const before = after(view, "void MultiContentsView::BeforeApplyLayout(");
  inOrder(before, "SyncZanInsetFrameVisuals(", "if (!target_content_bounds_)");
  assert.match(before, /const bool is_in_split = IsInSplitView\(\);\s+SyncZanInsetFrameVisuals\([^;]+is_in_split,[^;]+false\);/);
  assert.match(view, /ShouldUseInsetCornerMask\(zan::IsShellEnabled\(\), is_normal,\s*is_fullscreen, is_in_split,/);
});

test("the popup creation guard precedes the prewarm pool and its fast paths", () => {
  const base = postImage("chrome/browser/ui/views/omnibox/omnibox_popup_presenter_base.cc");
  const create = after(base, "OmniboxPopupPresenterBase::GetOrCreateWebUIContent(CreationReason reason)");
  inOrder(create, "if (ShouldSuppressZanPopup())", "if (auto* content = GetWebUIContent())");
  inOrder(create, "return nullptr;", "if (IsPrewarm(reason))");
});

test("Windows shell dialogs never treat a WS_CHILD member window as their owner", () => {
  const base = postImage("ui/shell_dialogs/base_shell_dialog_win.cc");
  const begin = base.split("BaseShellDialogImpl::BeginRun(")[1].split("void BaseShellDialogImpl::EndRun")[0];
  inOrder(begin, "owner = ResolveRootOwner(owner);", "CHECK(!owner || owner == GetAncestor(owner, GA_ROOT),");
  const running = base.split("bool BaseShellDialogImpl::IsRunningDialogForOwner(HWND owner) const {")[1];
  inOrder(running, "owner = ResolveRootOwner(owner);", "GetOwners().find(owner)");
  assert.ok(base.includes("SetOwnerEnabled(ResolveRootOwner(owner), false);"));
  const select = postImage("ui/shell_dialogs/select_file_dialog_win.cc");
  inOrder(select, "BeginRun(owner);", "HWND dialog_owner = run_state->owner;", "default_extension, dialog_owner,", "std::move(run_state)");
  assert.ok(!/default_extension, owner,/.test(select), "the raw owner must not reach DoSelectFileOnDialogTaskRunner");
});

// Closing the last tab pre-inserts the invisible placeholder in the BACKGROUND: activating it before the closing tab
// leaves the strip hides then re-shows the page around an async beforeunload (a #F4F4F6 frame, then the old page
// again) and pushes the first empty-NTP snapshot while the closing tab is still in the model.
// (CloseTabs' own signature sits in a hunk header, so its pre-insert is anchored on the guard only it carries.)
const placeholderInsertFlags = (source) => {
  assert.equal(source.split("zan::MarkAsEmptyPlaceholderTab(wc.get());").length - 1, 2, "exactly the ExecuteCloseTabs and CloseTabs pre-inserts");
  return ["void TabStripModel::ExecuteCloseTabs(", "if (!reentrancy_guard_ && !closing_all_) {"].map((anchor) => {
    const body = after(source, anchor);
    const mark = body.indexOf("zan::MarkAsEmptyPlaceholderTab(wc.get());");
    assert.ok(mark >= 0, `${anchor} must mark a pre-inserted placeholder`);
    const append = body.slice(mark).match(/^[^\n]*\n\s*zan_placeholder = wc\.get\(\);\n\s*AppendWebContents\(std::move\(wc\), \/\*foreground=\*\/(true|false)\);/);
    assert.ok(append, `${anchor} must append the placeholder right after marking it`);
    return append[1];
  });
};

test("the last-tab close placeholder is appended in the background", () => {
  assert.deepEqual(placeholderInsertFlags(postImage("chrome/browser/ui/tabs/tab_strip_model.cc")), ["false", "false"]);
});

test("a foreground last-tab close placeholder fails the contract", () => {
  const source = postImage("chrome/browser/ui/tabs/tab_strip_model.cc");
  const flipped = source.replaceAll("AppendWebContents(std::move(wc), /*foreground=*/false);", "AppendWebContents(std::move(wc), /*foreground=*/true);");
  assert.notEqual(flipped, source);
  assert.deepEqual(placeholderInsertFlags(flipped), ["true", "true"]);
  const unmarked = source.replace("zan::MarkAsEmptyPlaceholderTab(wc.get());", "");
  assert.throws(() => placeholderInsertFlags(unmarked), assert.AssertionError);
});

test("each declared behavior contract names runnable tests", () => {
  for (const c of manifest.contracts) {
    for (const id of [...c.positiveTestIds, ...c.negativeTestIds]) {
      const [rel, title] = id.split("#");
      const src = fs.readFileSync(path.join(root, rel), "utf8");
      if (title !== undefined) assert.ok(src.includes("test(" + JSON.stringify(title) + ","), id);
    }
  }
});

test("Chromium downgrade user-data snapshot restore is unconditionally disabled", () => {
  const delegate = postImage("chrome/browser/downgrade/downgrade_manager_delegate_impl.cc");
  assert.match(
    delegate,
    /bool DowngradeManagerDelegateImpl::UserDataSnapshotEnabled\(\) const \{\n\s+\/\/[^\n]*\n\s+return false;\n\}/,
  );
  assert.doesNotMatch(delegate, /IsEnterpriseDevice|RetrieveDMToken/);
});

const assertVizReentrancyContract = (viz, vizHeader, texView) => {
  // Header: TryCreateContextsForGpuCompositing takes gpu_channel_host by reference
  assert.match(
    vizHeader,
    /gpu::ContextResult TryCreateContextsForGpuCompositing\(\s*scoped_refptr<gpu::GpuChannelHost>& gpu_channel_host\);/,
  );

  // Hunk 1: SharedMainThreadRasterContextProvider()
  const shared = viz.split("if (!main_context_provider_) {")[1]?.split("if (gpu_compositing) {")[0] ?? "";
  assert.ok(shared.length > 0, "missing SharedMainThreadRasterContextProvider hunk");
  inOrder(shared, "gpu_channel_establish_factory_->EstablishGpuChannelSync();", "if (is_gpu_compositing_disabled_) {\n        return nullptr;");
  inOrder(shared, "if (is_gpu_compositing_disabled_) {\n        return nullptr;", "TryCreateContextsForGpuCompositing(gpu_channel_host);");
  assert.match(
    shared,
    /if \(gpu::IsFatalOrSurfaceFailure\(context_result\) &&\s+!is_gpu_compositing_disabled_\) \{\s+DisableGpuCompositing\(nullptr\);/,
  );

  // Hunk 2: OnEstablishedGpuChannel()
  const onEstablished = viz.split("if (gpu_compositing) {")[1]?.split("VizProcessTransportFactory::TryCreateContextsForGpuCompositing(")[0] ?? "";
  assert.ok(onEstablished.length > 0, "missing OnEstablishedGpuChannel hunk");
  inOrder(onEstablished, "TryCreateContextsForGpuCompositing(gpu_channel_host);", "if (!compositor_weak_ptr) {\n      return;");
  assert.match(
    onEstablished,
    /if \(!is_gpu_compositing_disabled_\) \{\s+DisableGpuCompositing\(compositor\);\s+\}\s+gpu_compositing = false;/,
  );

  // Hunk 3 & 4: TryCreateContextsForGpuCompositing() signature, retry guard, and non-moving CreateContextProvider
  const tryCreate = after(viz, "VizProcessTransportFactory::TryCreateContextsForGpuCompositing(");
  assert.match(
    tryCreate,
    /^VizProcessTransportFactory::TryCreateContextsForGpuCompositing\(\s*scoped_refptr<gpu::GpuChannelHost>& gpu_channel_host\)\s*\{/,
  );
  const retry = after(tryCreate, 'UMA_HISTOGRAM_BOOLEAN("GPU.EstablishGpuChannelSyncRetry",');
  inOrder(retry, "if (is_gpu_compositing_disabled_) {\n      return gpu::ContextResult::kFatalFailure;", "if (!gpu_channel_host) {");
  assert.match(
    tryCreate,
    /main_context_provider_ = CreateContextProvider\(\s*gpu_channel_host,\s*\/\*supports_locking=\*\/false,/,
  );
  assert.doesNotMatch(tryCreate, /CreateContextProvider\(\s*std::move\(gpu_channel_host\)/);

  // Overlay: ZanInvarTextureViewWin::BindContextProvider()
  const bind = after(texView, "void ZanInvarTextureViewWin::BindContextProvider() {").split("\n}\n")[0];
  assert.match(
    bind,
    /^void ZanInvarTextureViewWin::BindContextProvider\(\) \{\n  if \(context_provider_\) return;\n  auto\* gpu = content::GpuDataManager::GetInstance\(\);\n  if \(gpu && !gpu->HardwareAccelerationEnabled\(\)\) return;/,
  );
  inOrder(bind, "if (gpu && !gpu->HardwareAccelerationEnabled()) return;", "SharedMainThreadRasterContextProvider()");
};

test("VizProcessTransportFactory guards software-compositing re-entrancy after EstablishGpuChannelSync", () => {
  assertVizReentrancyContract(
    postImage("content/browser/compositor/viz_process_transport_factory.cc"),
    postImage("content/browser/compositor/viz_process_transport_factory.h"),
    overlay("zan_invar_texture_view_win.cc"),
  );
});

test("removing VizProcessTransportFactory re-entrancy or BindContextProvider hardware-accel guards fails the contract", () => {
  const viz = postImage("content/browser/compositor/viz_process_transport_factory.cc");
  const vizHeader = postImage("content/browser/compositor/viz_process_transport_factory.h");
  const texView = overlay("zan_invar_texture_view_win.cc");
  const vizMutations = [
    viz.replace("if (is_gpu_compositing_disabled_) {\n        return nullptr;\n      }", ""),
    viz.replace(" &&\n          !is_gpu_compositing_disabled_", ""),
    viz.replace("if (!compositor_weak_ptr) {\n      return;\n    }", ""),
    viz.replace("if (!is_gpu_compositing_disabled_) {\n        DisableGpuCompositing(compositor);\n      }", "DisableGpuCompositing(compositor);"),
    viz.replace("scoped_refptr<gpu::GpuChannelHost>& gpu_channel_host) {", "scoped_refptr<gpu::GpuChannelHost> gpu_channel_host) {"),
    viz.replace("if (is_gpu_compositing_disabled_) {\n      return gpu::ContextResult::kFatalFailure;\n    }", ""),
    viz.replace("main_context_provider_ = CreateContextProvider(\n        gpu_channel_host,", "main_context_provider_ = CreateContextProvider(\n        std::move(gpu_channel_host),"),
  ];
  for (const mutated of vizMutations) {
    assert.notEqual(mutated, viz);
    assert.throws(() => assertVizReentrancyContract(mutated, vizHeader, texView), assert.AssertionError);
  }
  const mutatedHeader = vizHeader.replace("scoped_refptr<gpu::GpuChannelHost>& gpu_channel_host);", "scoped_refptr<gpu::GpuChannelHost> gpu_channel_host);");
  assert.notEqual(mutatedHeader, vizHeader);
  assert.throws(() => assertVizReentrancyContract(viz, mutatedHeader, texView), assert.AssertionError);

  for (const mutatedTexView of [
    texView.replace("if (gpu && !gpu->HardwareAccelerationEnabled()) return;", ""),
    texView.replace("if (context_provider_) return;\n", "if (context_provider_) return;\n  return;\n"),
  ]) {
    assert.notEqual(mutatedTexView, texView);
    assert.throws(() => assertVizReentrancyContract(viz, vizHeader, mutatedTexView), assert.AssertionError);
  }
});

const assertSentryCrashpadContract = (macClient, macPolicyClient, winClient, contentClient, crashKeys, browserPrefs, posixMetrics, winMetrics, sidebar) => {
  // Both macOS and Windows crash clients resolve upload URL, annotations, unattended guard, and opt-out sentinel.
  for (const client of [macClient, winClient]) {
    assert.ok(client.includes("zan::IsCrashUploadDisabledForCurrentProcess("));
    assert.ok(client.includes("if (GetUploadUrl().empty() || IsRunningUnattended()) {\n    return false;\n  }"));
    assert.ok(client.includes("return zan::ResolveCrashUploadUrl();"));
    assert.ok(client.includes("return zan::BuildExtraCrashAnnotations("));
  }
  assert.ok(macClient.includes("zan::HasCrashOptOutSentinel(crash_dir.value())"));
  assert.ok(winClient.includes("zan::HasCrashOptOutSentinelW(crash_dir)"));
  // Policy may only force-disable crash reporting; force-enable must fall through to Zan's guards.
  assert.ok(macPolicyClient.includes("ZAN_CRASH_POLICY_ONLY_FORCE_DISABLE"));
  assert.ok(macPolicyClient.includes("!metrics_reporting_enabled"));
  assert.ok(winClient.includes("ZAN_CRASH_POLICY_ONLY_FORCE_DISABLE"));
  assert.ok(winClient.includes("!enforced_enabled"));

  // Chromium UMA metrics must not clobber Zan's Crashpad upload consent on startup.
  assert.ok(posixMetrics.includes("ZAN_CRASH_NO_UMA_CLOBBER"));
  assert.ok(!posixMetrics.includes("crash_reporter::SetUploadConsent(consented);"));
  assert.ok(winMetrics.includes("ZAN_CRASH_NO_UMA_CLOBBER"));
  assert.ok(!winMetrics.includes("SetUploadConsent_ExportThunk(may_record_and_upload)"));

  // PII scrubbing: SetActiveURL is a no-op, IsBoringSwitch filters sensitive flags first, and feature params are stripped.
  const activeUrl = after(contentClient, "void ChromeContentClient::SetActiveURL(");
  assert.doesNotMatch(activeUrl.split("\n}\n")[0], /url-chunk|top-origin/);
  assert.match(activeUrl.split("\n}\n")[0], /\breturn;/);
  const boring = after(crashKeys, "bool IsBoringSwitch(const std::string& flag) {");
  inOrder(boring, "if (zan::IsSensitiveCrashFlag(flag)) {\n    return true;\n  }", "if (crash_keys::IsDefaultBoringSwitch(flag))");
  assert.ok(crashKeys.includes("ZAN_CRASH_PII_STRIP_FEATURE_PARAMS"));
  assert.ok(crashKeys.includes("zan::StripFeatureParams("));
  assert.ok(!crashKeys.includes("SetFeaturesFromCommandLine(command_line);"));

  // Local State pref defaults to true (opt-out) and sidebar syncs sentinel via GetCrashpadDatabasePath() + effective_upload consent.
  assert.ok(browserPrefs.includes('registry->RegisterBooleanPref("zan.crash_reporting_enabled", true);'));
  assert.ok(sidebar.includes('snap.Set("crashReportingEnabled",'));
  assert.ok(sidebar.includes("kCrashReportingEnabledPref"));
  assert.ok(sidebar.includes("crash_reporter::GetCrashpadDatabasePath()"));
  assert.ok(sidebar.includes('"sentinel_sync_failed"'));
  assert.ok(sidebar.includes("const bool effective_upload =\n      enabled && !IsCrashUploadDisabledInBrowserProcess() &&\n      !zan::ResolveCrashUploadUrl().empty();"));
  assert.ok(sidebar.includes("crash_reporter::SetUploadConsent(effective_upload);"));
  assert.ok(sidebar.includes("SetUploadConsent_ExportThunk(effective_upload);"));
};

test("Sentry Crashpad patches enforce URL resolution, opt-out consent, PII scrubbing, and Local State sync", () => {
  assertSentryCrashpadContract(
    postImage("chrome/app/chrome_crash_reporter_client.cc"),
    postImage("chrome/app/chrome_crash_reporter_client_mac.mm"),
    postImage("chrome/app/chrome_crash_reporter_client_win.cc"),
    postImage("chrome/common/chrome_content_client.cc"),
    postImage("chrome/common/crash_keys.cc"),
    postImage("chrome/browser/prefs/browser_prefs.cc"),
    postImage("chrome/installer/util/google_update_settings_posix.cc"),
    postImage("chrome/browser/metrics/chrome_metrics_services_manager_client.cc"),
    overlay("zan_invar_sidebar.cc"),
  );
});

test("removing Crashpad PII scrubbing, unattended guard, or opt-out sentinel fails the contract", () => {
  const macClient = postImage("chrome/app/chrome_crash_reporter_client.cc");
  const macPolicyClient = postImage("chrome/app/chrome_crash_reporter_client_mac.mm");
  const winClient = postImage("chrome/app/chrome_crash_reporter_client_win.cc");
  const contentClient = postImage("chrome/common/chrome_content_client.cc");
  const crashKeys = postImage("chrome/common/crash_keys.cc");
  const browserPrefs = postImage("chrome/browser/prefs/browser_prefs.cc");
  const posixMetrics = postImage("chrome/installer/util/google_update_settings_posix.cc");
  const winMetrics = postImage("chrome/browser/metrics/chrome_metrics_services_manager_client.cc");
  const sidebar = overlay("zan_invar_sidebar.cc");

  assert.throws(
    () => assertSentryCrashpadContract(macClient.replace("zan::HasCrashOptOutSentinel(crash_dir.value())", "false"), macPolicyClient, winClient, contentClient, crashKeys, browserPrefs, posixMetrics, winMetrics, sidebar),
    assert.AssertionError,
  );
  assert.throws(
    () => assertSentryCrashpadContract(macClient, macPolicyClient.replace("!metrics_reporting_enabled", "true"), winClient, contentClient, crashKeys, browserPrefs, posixMetrics, winMetrics, sidebar),
    assert.AssertionError,
  );
  assert.throws(
    () => assertSentryCrashpadContract(macClient, macPolicyClient, winClient.replace("!enforced_enabled", "true"), contentClient, crashKeys, browserPrefs, posixMetrics, winMetrics, sidebar),
    assert.AssertionError,
  );
  assert.throws(
    () => assertSentryCrashpadContract(macClient, macPolicyClient, winClient.replace("if (GetUploadUrl().empty() || IsRunningUnattended()) {\n    return false;\n  }", ""), contentClient, crashKeys, browserPrefs, posixMetrics, winMetrics, sidebar),
    assert.AssertionError,
  );
  assert.throws(
    () => assertSentryCrashpadContract(macClient, macPolicyClient, winClient, contentClient.replace("return;", 'active_url.Set("url-chunk");'), crashKeys, browserPrefs, posixMetrics, winMetrics, sidebar),
    assert.AssertionError,
  );
  assert.throws(
    () => assertSentryCrashpadContract(macClient, macPolicyClient, winClient, contentClient, crashKeys.replace("if (zan::IsSensitiveCrashFlag(flag)) {\n    return true;\n  }", ""), browserPrefs, posixMetrics, winMetrics, sidebar),
    assert.AssertionError,
  );
  assert.throws(
    () => assertSentryCrashpadContract(macClient, macPolicyClient, winClient, contentClient, crashKeys.replace("SetFeaturesFromCommandLine(sanitized_features);", "SetFeaturesFromCommandLine(command_line);"), browserPrefs, posixMetrics, winMetrics, sidebar),
    assert.AssertionError,
  );
  assert.throws(
    () => assertSentryCrashpadContract(macClient, macPolicyClient, winClient, contentClient, crashKeys, browserPrefs.replace("true);", "false);"), posixMetrics, winMetrics, sidebar),
    assert.AssertionError,
  );
  assert.throws(
    () => assertSentryCrashpadContract(macClient, macPolicyClient, winClient, contentClient, crashKeys, browserPrefs, posixMetrics + "\ncrash_reporter::SetUploadConsent(consented);", winMetrics, sidebar),
    assert.AssertionError,
  );
  assert.throws(
    () => assertSentryCrashpadContract(macClient, macPolicyClient, winClient, contentClient, crashKeys, browserPrefs, posixMetrics, winMetrics + "\nSetUploadConsent_ExportThunk(may_record_and_upload);", sidebar),
    assert.AssertionError,
  );
  assert.throws(
    () => assertSentryCrashpadContract(macClient, macPolicyClient, winClient, contentClient, crashKeys, browserPrefs, posixMetrics, winMetrics, sidebar.replace("effective_upload", "enabled")),
    assert.AssertionError,
  );
});

function assertUpdateRestartPreserveCancelContract(appController, browserShutdown) {
  const inSeq = (text, needles, label) => {
    let pos = 0;
    for (const needle of needles) {
      const idx = text.indexOf(needle, pos);
      assert.notEqual(idx, -1, `${label}: missing "${needle}" after offset ${pos}`);
      pos = idx + needle.length;
    }
  };
  inSeq(
    appController,
    [
      "void CancelZanUpdateRestartPreserve()",
      "zan::CancelUpdateRestartPreserve();",
      "local_state->ClearPref(zan::kPreserveSessionNextRestorePref);",
    ],
    "app_controller_mac.mm CancelZanUpdateRestartPreserve helper",
  );
  inSeq(
    appController,
    [
      "- (void)tryToTerminateApplication {",
      "if ([self confirmQuitIfNeeded] == ConfirmQuitResultAborted) {",
      "CancelZanUpdateRestartPreserve();",
      "return;",
      "if (![self shouldQuitWithInProgressDownloads]) {",
      "CancelZanUpdateRestartPreserve();",
      "return;",
      "DownloadCoreService::CancelAllDownloads(",
      "CancelZanUpdateRestartPreserve();",
      "return;",
      "- (void)stopTryingToTerminateApplication {",
      "CancelZanUpdateRestartPreserve();",
    ],
    "app_controller_mac.mm early-cancel update-preserve disarmament",
  );
  inSeq(
    browserShutdown,
    [
      "ConsumeUpdateRestartPreserveArmed()",
      "SetBoolean(\n        zan::kPreserveSessionNextRestorePref, true);",
      "CommitPendingWrite();",
      "zan::CancelUpdateRestartPreserve();",
      "pref_service->ClearPref(zan::kPreserveSessionNextRestorePref);",
    ],
    "browser_shutdown.cc update-preserve commit on shutdown and cancel on SetTryingToQuit(false)",
  );
}

test("macOS tryToTerminateApplication early cancel and browser_shutdown update-preserve lifecycle", () => {
  const appController = postImage("chrome/browser/app_controller_mac.mm");
  const browserShutdown = postImage("chrome/browser/lifetime/browser_shutdown.cc");
  assertUpdateRestartPreserveCancelContract(appController, browserShutdown);

  // Removing disarmament from the in-progress downloads branch must fail.
  const broken = appController.replace(
    "if (![self shouldQuitWithInProgressDownloads]) {\n    CancelZanUpdateRestartPreserve();\n    return;",
    "if (![self shouldQuitWithInProgressDownloads]) {\n    return;",
  );
  assert.notEqual(broken, appController, "mutation must change app_controller_mac section");
  assert.throws(
    () => assertUpdateRestartPreserveCancelContract(broken, browserShutdown),
    assert.AssertionError,
  );
});

test("a wandered pin of a restored session comes back at its page", () => {
  const restore = postImage("chrome/browser/ui/browser_tabrestore.cc");
  inOrder(restore, "zan::RestoreTabPlacement(web_contents.get(), extra_data);", "zan::RestoreAtPin(web_contents.get(), entries,");
  assert.ok(restore.includes("  if (from_session_restore) {  // ZAN_RESTORE_AT_PIN\n"));
});

const assertPromotionalStartupInfobarsSuppressed = (infobarUtils) => {
  assert.ok(infobarUtils.includes("if (!zan::IsShellEnabled() && !google_apis::HasAPIKeyConfigured()) {  // ZAN_SUPPRESS_API_KEYS_INFOBAR"));
  assert.ok(
    infobarUtils.includes(
      "  // ZAN_SUPPRESS_STARTUP_LAUNCH_INFOBAR\n  if (!zan::IsShellEnabled()) {\n    if (auto* startup_launch_manager =\n            StartupLaunchManager::From(g_browser_process)) {",
    ),
  );
  assert.ok(
    infobarUtils.includes(
      "  // ZAN_SUPPRESS_PROMOTIONAL_STARTUP_INFOBARS\n  if (zan::IsShellEnabled() || is_web_app ||\n      startup_command_line.HasSwitch(switches::kNoDefaultBrowserCheck) ||\n      startup_command_line.HasSwitch(switches::kNoFirstRun)) {\n    return;",
    ),
  );
};

test("Zan suppresses Chromium promotional startup infobars even without --no-first-run", () => {
  assertPromotionalStartupInfobarsSuppressed(postImage("chrome/browser/ui/startup/infobar_utils.cc"));
});

test("removing startup infobar suppression guards fails the contract", () => {
  const infobarUtils = postImage("chrome/browser/ui/startup/infobar_utils.cc");
  const mutations = [
    infobarUtils.replace("if (!zan::IsShellEnabled()) {\n    if (auto* startup_launch_manager =", "if (true) {\n    if (auto* startup_launch_manager ="),
    infobarUtils.replace("if (zan::IsShellEnabled() || is_web_app ||", "if (is_web_app ||"),
    infobarUtils.replace("!zan::IsShellEnabled() && !google_apis::HasAPIKeyConfigured()", "!google_apis::HasAPIKeyConfigured()"),
  ];
  for (const mutated of mutations) {
    assert.notEqual(mutated, infobarUtils);
    assert.throws(() => assertPromotionalStartupInfobarsSuppressed(mutated), assert.AssertionError);
  }
});

test("a native tab the sidebar has hidden never opens its hover card", () => {
  const controller = postImage("chrome/browser/ui/views/tabs/hovercard/tab_hover_card_controller.cc");
  assert.ok(squash(controller).includes("if (anchor_target && (!anchor_target->IsValidHoverCardTarget() || " +
    "!anchor_target->GetView()->IsDrawn())) { anchor_target = nullptr; }"));
});

function assertDownloadBubbleOnlyForDecisions(source) {
  assert.match(source, /OnNewItem\(may_show_animation &&\s+!zan::AnnouncesDownloads\(browser_\) &&/);
  // (what NeedsBubble says of each state: ui/scripts/download_announce_test.py)
  const gate =
    /if \(may_show_details && is_done && zan::AnnouncesDownloads\(browser_\)\) \{\s*may_show_details =\s*NeedsBubble\(GetDownloadUIModels\(\/\*is_main_view=\*\/false\)\);\s*\}\s*display_controller_->OnUpdatedItem\(is_done, may_show_details\);/g;
  assert.equal(source.match(gate)?.length, 2, "downloads and offline items are both gated");
}

test("Chromium's download bubble opens under Zan only for a download that awaits a decision", () => {
  assertDownloadBubbleOnlyForDecisions(postImage("chrome/browser/download/bubble/download_bubble_ui_controller.cc"));
});

function assertBlockSettledOnceShown(source) {
  // (which rows count as shown: ui/scripts/download_announce_test.py)
  assert.match(squash(source), /OnPartialViewClosed, weak_factory_\.GetWeakPtr\(\)\)\); if \(zan::AnnouncesDownloads\(browser_view_->browser\(\)\)\) \{ bubble_widget->GetCompositor\(\) ->RequestSuccessfulPresentationTimeForNextFrame\(base::BindOnce\( &SettleShownBlocks,/);
}

test("a blocked download is settled only once the bubble has been on screen", () => {
  const source = postImage("chrome/browser/ui/views/download/bubble/download_toolbar_ui_controller.cc");
  assertBlockSettledOnceShown(source);
  for (const mutated of [
    source.replace("if (zan::AnnouncesDownloads(browser_view_->browser())) {", "{"),
    source.replace("->RequestSuccessfulPresentationTimeForNextFrame(base::BindOnce(\n              &SettleShownBlocks", "SettleShownBlocks("),
  ]) {
    assert.notEqual(mutated, source);
    assert.throws(() => assertBlockSettledOnceShown(mutated), assert.AssertionError);
  }
});

test("a download bubble that opens by itself, or never for a warning, fails the contract", () => {
  const source = postImage("chrome/browser/download/bubble/download_bubble_ui_controller.cc");
  const mutations = [
    source.replace("if (may_show_details && is_done && zan::AnnouncesDownloads(browser_)) {", "if (false) {"),
    source.replace("!zan::AnnouncesDownloads(browser_) &&", "true &&"),
    source.replace(/may_show_details =\s*NeedsBubble\([\s\S]*?\);/, "may_show_details = false;"),
  ];
  for (const mutated of mutations) {
    assert.notEqual(mutated, source);
    assert.throws(() => assertDownloadBubbleOnlyForDecisions(mutated), assert.AssertionError);
  }
});

function assertNoStackSamplingOutsideChrome(source) {
  // (what a real build then hands its child processes: engine/scripts/stack-profiler-judge.mjs)
  assert.match(squash(source), /if \(command_line->HasSwitch\(switches::kDisableStackProfiler\)\) return \{std::nullopt, std::nullopt\}; #if BUILDFLAG\(CHROME_FOR_TESTING\) \|\| !BUILDFLAG\(GOOGLE_CHROME_BRANDING\) [^#{}]*if \(!::IsBrowserTestModeEnabled\(\)\) \{ return \{std::nullopt, std::nullopt\}; \} #endif const std::optional<version_info::Channel> release_channel =/);
}

test("a build that is not Chrome never starts the stack sampling profiler", () => {
  const source = postImage("chrome/common/profiler/thread_profiler_configuration.cc");
  assertNoStackSamplingOutsideChrome(source);
  for (const mutated of [
    source.replace(" || !BUILDFLAG(GOOGLE_CHROME_BRANDING)", ""),
    source.replace("|| !BUILDFLAG(GOOGLE_CHROME_BRANDING)", "|| BUILDFLAG(GOOGLE_CHROME_BRANDING)"),
    source.replace("if (!::IsBrowserTestModeEnabled()) {\n    return {std::nullopt, std::nullopt};\n  }\n#endif", "#endif"),
    source.replace("#endif\n\n  const std::optional<version_info::Channel> release_channel", "#else\n  const std::optional<version_info::Channel> release_channel"),
  ]) {
    assert.notEqual(mutated, source);
    assert.throws(() => assertNoStackSamplingOutsideChrome(mutated), assert.AssertionError);
  }
});

// The judge of the real build, on looks a real run cannot be made to give on demand.
const profilerLook = (root, ...owned) => ({ root: root === null ? null : { pid: 1, ppid: 0, args: root }, owned: owned.map((args, i) => ({ pid: 10 + i, ppid: 1, args })) });
const profilerDb = "/p/Crashpad";
const profilerKinds = (gpu = "") => ["helper --type=gpu-process" + gpu, "helper --type=utility --utility-sub-type=network.mojom.NetworkService",
  "helper --type=renderer", `chrome_crashpad_handler --database=${profilerDb}`];

test("the stack profiler judge keeps what it saw once and needs its evidence at the last look", () => {
  const browser = "Chromium --user-data-dir=/p";
  const clean = judgeStackProfiler([profilerLook(browser, ...profilerKinds())], { database: profilerDb, platform: "darwin" });
  assert.deepEqual([clean.exit, clean.failed, clean.unjudged], [0, [], []]);
  // a GPU process that carried the switch and is gone, the browser dead, an orphaned handler left: still a failure
  const died = judgeStackProfiler([profilerLook(browser, ...profilerKinds(" --start-stack-profiler")), profilerLook(null, profilerKinds()[3])],
    { database: profilerDb, platform: "darwin" });
  assert.equal(died.exit, 1);
  assert.match(died.failed[0], /1 processes carried --start-stack-profiler: gpu-process/);
  // nothing carried it, but the last look cannot say so of a whole browser: not judged, never a pass
  for (const last of [profilerLook(null, profilerKinds()[3]), profilerLook(browser, ...profilerKinds().slice(1)), profilerLook("", ...profilerKinds()),
    profilerLook(browser, ...profilerKinds().slice(0, 3), "chrome_crashpad_handler --database=/elsewhere/Crashpad")]) {
    const r = judgeStackProfiler([profilerLook(browser, ...profilerKinds()), last], { database: profilerDb, platform: "darwin" });
    assert.equal(r.exit, 2, JSON.stringify(r));
    assert.deepEqual(r.passed, []);
  }
  // before the fix: seen once is enough, never seen is a failure
  assert.equal(judgeStackProfiler([profilerLook(browser, ...profilerKinds("  --start-stack-profiler"))], { database: profilerDb, expectSampling: true, platform: "darwin" }).exit, 0);
  assert.equal(judgeStackProfiler([profilerLook(browser, ...profilerKinds())], { database: profilerDb, expectSampling: true, platform: "darwin" }).exit, 1);
});

test("the stack profiler judge refuses a browser whose command line decides sampling, in every spelling", () => {
  for (const [args, platform] of [["Chromium --disable-stack-profiler", "darwin"], ["Chromium -disable-stack-profiler --x", "darwin"],
    ["chrome.exe /Disable-Stack-Profiler", "win32"], ["chrome.exe -DISABLE-STACK-PROFILER", "win32"], ["\"chrome.exe\" \"--disable-stack-profiler\"", "win32"],
    ["Chromium --start-stack-profiler=browser-test", "darwin"]]) {
    const r = judgeStackProfiler([profilerLook(args, ...profilerKinds())], { database: profilerDb, platform });
    assert.equal(r.exit, 2, args);
    assert.match(r.unjudged.join("\n"), /the browser's own command line carries/);
  }
  assert.equal(hasSwitch("Chromium /disable-stack-profiler", "disable-stack-profiler", "darwin"), false);
  assert.equal(hasSwitch("Chromium --Disable-Stack-Profiler", "disable-stack-profiler", "darwin"), false);
  assert.equal(hasSwitch("Chromium --disable-stack-profiler-not", "disable-stack-profiler", "darwin"), false);
  assert.equal(hasSwitch("helper --type=gpu-process -start-stack-profiler", "start-stack-profiler", "darwin"), true);
  assert.throws(() => execFileSync(process.execPath, [path.join(root, "engine/scripts/stack-profiler-judge.mjs"), "--app", "x", "--", "-disable-stack-profiler"], { stdio: "pipe" }),
    (e) => e.status === 2 && /unknown argument --/.test(String(e.stderr)));
});

function assertResizeDisarmsCALayerParamsDedupe(source) {
  // (what the dedupe then does with the next frame: ui/scripts/mac_window_reveal_test.py)
  assert.match(squash(source.replace(/^\s*\/\/[^\n]*\n/gm, "")),
    /void RootCompositorFrameSinkImpl::Resize\(const gfx::Size& size\) \{ if \(!display_->resize_based_on_root_surface\(\)\) display_->Resize\(size\); #if BUILDFLAG\(IS_APPLE\) next_forced_ca_layer_params_update_time_ = base::TimeTicks\(\); #endif \}/);
}

test("a display resize lets the next frame's CALayerParams through to the browser", () => {
  assertResizeDisarmsCALayerParamsDedupe(postImage("components/viz/service/frame_sinks/root_compositor_frame_sink_impl.cc"));
});

test("a resize that leaves the CALayerParams dedupe armed fails the contract", () => {
  const source = postImage("components/viz/service/frame_sinks/root_compositor_frame_sink_impl.cc");
  for (const mutated of [
    source.replace("  next_forced_ca_layer_params_update_time_ = base::TimeTicks();\n", ""),
    source.replace("= base::TimeTicks();", "= base::TimeTicks::Now() + base::Seconds(10);"),
    source.replace("#if BUILDFLAG(IS_APPLE)\n  // Zan:", "#if !BUILDFLAG(IS_APPLE)\n  // Zan:"),
    source.replace("  if (!display_->resize_based_on_root_surface())\n    display_->Resize(size);\n#if", "  if (!display_->resize_based_on_root_surface()) {\n    display_->Resize(size);\n    return;\n  }\n#if"),
  ]) {
    assert.notEqual(mutated, source);
    assert.throws(() => assertResizeDisarmsCALayerParamsDedupe(mutated), assert.AssertionError);
  }
});
