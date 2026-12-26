// What the declared patches insert for the continue-session default and Route D member restore (#364) and the Peek
// entry points (#376), read from the new side of their hunks (the node applier checked the same text on fixtures).
import test from "node:test";
import assert from "node:assert/strict";
import { execFile, execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import os from "node:os";
import { Cdp, Unjudged } from "./e2e-ax-activation.mjs";
import { hasSwitch, judge as judgeStackProfiler } from "./stack-profiler-judge.mjs";
import {
  extractGoogleApiRequests,
  judgeGoogleApiKey,
  packagedKeyOf,
  redactKey,
} from "./google-api-key-judge.mjs";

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
  assert.match(throttles, /#if !BUILDFLAG\(IS_ANDROID\)[\s\S]*DevToolsNavigationThrottle::MaybeCreateAndAdd\(registry\);\s+zan::MaybeAddPinnedAutoPeekNavigationThrottle\(registry\);\s+zan::MaybeAddDrmNavigationThrottle\(registry\);\s+#endif/);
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

test("a focused page is offered tab undo and redo keys before the browser runs them", () => {
  const view = postImage("chrome/browser/ui/views/frame/browser_view.cc");
  const guard = view.split("ZAN_TAB_UNDO_PAGE_FIRST")[1];
  assert.match(guard, /^[\s\S]*?IsTabUndoOrRedoAccelerator\([\s\S]*?!focus_manager->HasPriorityHandler\(accelerator\)\) \{\s+return content::KeyboardEventProcessingResult::NOT_HANDLED;/);
  inOrder(view, "ZAN_TAB_UNDO_PAGE_FIRST", "browser_widget_->PreHandleKeyboardEvent(event)");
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
       "ResolveStandaloneShortcut(", "ReloadPage(", "CopyCurrentUrl(",
       "OpenUrlEditFromShortcut(", "ZoomPage(",
       'snap.Set("canGoBack", contents_->GetController().CanGoBack())',
       'snap.Set("canGoForward", contents_->GetController().CanGoForward())',
       'ok = GoHistory(method == "goBack" ? -1 : 1)']) {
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

function assertDownloadBubbleNeverByItself(source) {
  assert.match(source, /OnNewItem\(may_show_animation &&\s+!zan::AnnouncesDownloads\(browser_\) &&/);
  // (which windows those are: ui/scripts/download_announce_test.py)
  assert.equal(source.match(/bool may_show_details =\s+!zan::AnnouncesDownloads\(browser_\) && model\.ShouldShowInBubble\(\) &&/g)?.length, 2,
    "downloads and offline items are both gated");
  assert.equal(source.match(/may_show_details =/g).length, 2, "nothing opens it after all");
}

test("Chromium's download bubble never opens by itself where Zan lists the downloads", () => {
  assertDownloadBubbleNeverByItself(postImage("chrome/browser/download/bubble/download_bubble_ui_controller.cc"));
});

test("a download bubble that opens by itself fails the contract", () => {
  const source = postImage("chrome/browser/download/bubble/download_bubble_ui_controller.cc");
  for (const mutated of [
    source.replace("!zan::AnnouncesDownloads(browser_) && model.", "model."),
    source.replace("!zan::AnnouncesDownloads(browser_) &&\n", "true &&\n"),
    source + "\n  if (is_done) may_show_details = true;\n",
  ]) {
    assert.notEqual(mutated, source);
    assert.throws(() => assertDownloadBubbleNeverByItself(mutated), assert.AssertionError);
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

// The lines a declared patch adds to (`+`) and takes from (`-`) one upstream file.
function patchSides(rel) {
  const sides = { added: [], removed: [] };
  for (const p of manifest.apply.patches) {
    for (const block of fs.readFileSync(path.join(root, p), "utf8").split(/^(?=diff --git )/m)) {
      if (!block.startsWith(`diff --git a/${rel} b/${rel}\n`)) continue;
      for (const hunk of block.split(/^@@ [^\n]*@@[^\n]*\n/m).slice(1)) {
        for (const line of hunk.split("\n")) {
          if (line[0] === "+") sides.added.push(line.slice(1));
          if (line[0] === "-") sides.removed.push(line.slice(1));
        }
      }
    }
  }
  return { added: sides.added.join("\n"), removed: sides.removed.join("\n") };
}

// An assistive client that is not VoiceOver never gets the screen reader mode: setting AXEnhancedUserInterface on
// the application does what reading its role does. Each reason for a mode holds its own, so that VoiceOver quitting
// takes back VoiceOver's alone.
function assertEnhancedUiIsNotAScreenReader({ app, sides, shim, shimSides, host, hostSides, container, delegate }) {
  const has = (source, code) => assert.ok(squash(source).includes(squash(code)), code);
  for (const [source, what] of [[app, "the browser"], [shim, "an app shim"]]) {
    assert.match(source, /if \(\[attribute isEqualToString:@"AXEnhancedUserInterface"\] &&\s+\[value boolValue\]\) \{\s+\[self enableAccessibilityForAssistiveTechnology\];\s+\}\s+return \[super accessibilitySetValue:value forAttribute:attribute\];/, what);
    assert.match(source, /\[self enableAccessibilityForAssistiveTechnology\];\s+return \[super accessibilityRole\];/, what);
  }
  // the client's handle: native APIs under SonomaAccessibilityActivationRefinements; the system's: everything but
  // the screen reader mode, when macOS says Switch Control or Voice Control is on. Neither looks at VoiceOver's.
  has(app, `- (void)enableAccessibilityForAssistiveTechnology {
  content::BrowserAccessibilityState* state =
      content::BrowserAccessibilityState::GetInstance();
  if (!_scoped_accessibility_mode_general) {
    ui::AXMode mode = _sonomaAccessibilityRefinementsAreActive
                          ? ui::AXMode(ui::AXMode::kNativeAPIs)
                          : ui::kAXModeBasic;
    _scoped_accessibility_mode_general =
        state->CreateScopedModeForProcess(mode | ui::AXMode::kFromPlatform);
  }
  if (!_scoped_accessibility_mode_system &&
      [self systemAssistiveTechnologyIsOn]) {
    _scoped_accessibility_mode_system = state->CreateScopedModeForProcess(
        ui::kAXModeComplete | ui::AXMode::kFromPlatform);
  }
}`);
  // macOS is asked once a second at most: the application's role is read often
  has(app, `- (BOOL)systemAssistiveTechnologyIsOn {
  const base::TimeTicks now = base::TimeTicks::Now();
  if (!_systemAssistiveTechnologyAskedAt.is_null() &&
      now - _systemAssistiveTechnologyAskedAt < base::Seconds(1)) {
    return NO;
  }
  _systemAssistiveTechnologyAskedAt = now;
  if (NSWorkspace.sharedWorkspace.switchControlEnabled) {
    return YES;
  }
  CFStringRef domain = CFSTR("com.apple.Accessibility");
  CFPreferencesAppSynchronize(domain);
  Boolean valid = false;
  return CFPreferencesGetAppBooleanValue(CFSTR("CommandAndControlEnabled"),
                                         domain, &valid) &&
         valid;
}`);
  // the debounce that ended in the complete mode is gone, with its counter; -enableScreenReaderCompleteMode: is left
  // to -voiceOverStateChanged:, which the patch does not touch
  for (const gone of ["- (void)enableScreenReaderCompleteModeAfterDelay:(BOOL)enable {", "- (void)enableScreenReaderCompleteMode {",
    "[self enableScreenReaderCompleteModeAfterDelay:[value boolValue]];", "int _AXEnhancedUserInterfaceRequests;",
    "[self enableScreenReaderCompleteMode:YES];", "[self enableScreenReaderCompleteMode:NO];"]) {
    assert.ok(sides.removed.includes(gone), gone);
  }
  assert.doesNotMatch(sides.added, /enableScreenReaderCompleteMode|kScreenReader|performSelector|_scoped_accessibility_mode_voiceover/);
  assert.equal(sides.added.split("kAXModeComplete").length, 2);
  assert.doesNotMatch(sides.removed, /voiceOverStateChanged|_scoped_accessibility_mode_voiceover\b(?! *\))/);
  // an installed web app's shell: its application element asks the browser for what the browser's own gets
  // (kPartial), its web contents container for the basic tree (kComplete, whose old meaning nothing sends any more),
  // a walk only once a client has touched the application element
  assert.doesNotMatch(shimSides.added, /performSelector|AfterDelay/);
  has(shim, `- (void)enableAccessibilityForAssistiveTechnology {
  _assistiveTechnologySeen = YES;
  AppShimDelegate* delegate =
      base::apple::ObjCCastStrict<AppShimDelegate>(NSApp.delegate);
  [delegate enableAccessibilitySupport:
                chrome::mojom::AppShimScreenReaderSupportMode::kPartial];
}`);
  has(shim, `- (void)webContentsAccessibilityRequested:(NSNumber*)walking {
  if (_webContentsAccessibilityRequested ||
      (walking.boolValue && !_assistiveTechnologySeen)) {
    return;
  }
  _webContentsAccessibilityRequested = YES;
  AppShimDelegate* delegate =
      base::apple::ObjCCastStrict<AppShimDelegate>(NSApp.delegate);
  [delegate enableAccessibilitySupport:
                chrome::mojom::AppShimScreenReaderSupportMode::kComplete];
}`);
  // (its sender is upstream's own line, kept under the new name: neither added nor removed)
  assert.doesNotMatch(`${shimSides.added}\n${shimSides.removed}`, /ScreenReaderSupportMode::kComplete/);
  assert.match(squash(host), /case chrome::mojom::AppShimScreenReaderSupportMode::kComplete: \{ if \(!process_accessibility_mode_\) \{ process_accessibility_mode_ = content::BrowserAccessibilityState::GetInstance\(\) ->CreateScopedModeForProcess\(ui::kAXModeBasic \| ui::AXMode::kFromPlatform\); \} break; \} case chrome::mojom::AppShimScreenReaderSupportMode::kPartial: \{ chrome_browser_application_mac:: EnableAccessibilityForAssistiveTechnology\(\); break; \} \}/);
  assert.ok(hostSides.removed.includes("ui::kAXModeComplete | ui::AXMode::kFromPlatform);"));
  assert.doesNotMatch(hostSides.added, /kAXModeComplete|kScreenReader/);
  // the container: reading its role turns the basic tree on, and so does a walk that asks for what is below it
  // while it has no tree, once the native APIs are on. A shell process has no BrowserAccessibilityState to CHECK
  // on: the container asks its application object there.
  has(container, `if (root)
    return @[ root ];`);
  has(container, `if (_sonomaAccessibilityRefinementsAreActive) {
    [self webContentsReachedByAssistiveTechnology:YES];
  }
  return nil;
}`);
  has(container, `- (void)webContentsReachedByAssistiveTechnology:(BOOL)walking {`);
  has(container, `if (remote_cocoa::ApplicationBridge::IsOutOfProcessAppShim()) {
    static BOOL requested = NO;
    SEL request = NSSelectorFromString(@"webContentsAccessibilityRequested:");
    if (!requested && [NSApp respondsToSelector:request]) {
      requested = !walking;
      [NSApp performSelector:request withObject:@(walking) afterDelay:0];
    }
    return;
  }
  if (_basic_accessibility_mode) {
    return;
  }
  content::BrowserAccessibilityState* state =
      content::BrowserAccessibilityState::GetInstance();
  if (walking &&
      !state->GetAccessibilityMode().has_mode(ui::AXMode::kNativeAPIs)) {
    return;
  }
  _basic_accessibility_mode = state->CreateScopedModeForProcess(
      ui::kAXModeBasic | ui::AXMode::kFromPlatform);
}`);
  has(container, `[self webContentsReachedByAssistiveTechnology:NO];
  }

  return NSAccessibilityScrollAreaRole;`);
  // (asking the container for the focused element stays what upstream has: no request for web contents)
  assert.doesNotMatch(patchSides("content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm").added, /accessibilityFocusedUIElement|accessibilityHitTest/);
  // web contents on demand (RenderWidgetHostViewCocoa's role), on by default on macOS and still the user's to turn off
  assert.match(delegate, /#if BUILDFLAG\(IS_MAC\)\n(?:\s+\/\/[^\n]*\n)+\s+maybe_enable\("SonomaAccessibilityActivationRefinements",\s+"SonomaAccessibilityActivationRefinements"\);\n#endif\n/);
}

test("setting AXEnhancedUserInterface on Zan turns on the native APIs, never the screen reader mode", () => {
  const rels = { app: "chrome/browser/chrome_browser_application_mac.mm", shim: "chrome/app_shim/app_shim_application.mm",
    host: "chrome/browser/apps/app_shim/app_shim_host_mac.cc", container: "content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm" };
  const good = { app: postImage(rels.app), sides: patchSides(rels.app), shim: postImage(rels.shim), shimSides: patchSides(rels.shim),
    host: postImage(rels.host), hostSides: patchSides(rels.host), container: postImage(rels.container), delegate: postImage("chrome/app/chrome_main_delegate.cc") };
  assertEnhancedUiIsNotAScreenReader(good);
  const withAdded = (s, line) => ({ ...s, added: `${s.added}\n${line}` });
  const withoutRemoved = (s, line) => ({ ...s, removed: s.removed.replace(line, "") });
  const text = (key, from, to) => {
    const changed = good[key].replace(from, to);
    assert.notEqual(changed, good[key], `${key}: ${from}`);
    return { [key]: changed };
  };
  for (const mutation of [
    text("app", "[value boolValue]) {\n    [self enableAccessibilityForAssistiveTechnology];", "[value boolValue]) {\n    [self enableScreenReaderCompleteMode:YES];"),
    text("app", "? ui::AXMode(ui::AXMode::kNativeAPIs)", "? ui::kAXModeComplete"),
    text("app", "ui::AXMode mode = _sonomaAccessibilityRefinementsAreActive", "ui::AXMode mode = !_sonomaAccessibilityRefinementsAreActive"),
    // VoiceOver being on must not swallow the request, nor its handle be the one a request lands in
    text("app", "  if (!_scoped_accessibility_mode_general) {", "  if (_scoped_accessibility_mode_voiceover) {\n    return;\n  }\n  if (!_scoped_accessibility_mode_general) {"),
    text("app", "  if (!_scoped_accessibility_mode_general) {", "  {"),
    text("app", "_scoped_accessibility_mode_system = state->CreateScopedModeForProcess(", "_scoped_accessibility_mode_general = state->CreateScopedModeForProcess("),
    text("app", "if (!_scoped_accessibility_mode_system &&\n      [self systemAssistiveTechnologyIsOn]) {", "if ([self systemAssistiveTechnologyIsOn]) {"),
    // Switch Control and Voice Control: everything but the screen reader mode, no less and no more
    text("app", "ui::kAXModeComplete | ui::AXMode::kFromPlatform);\n  }\n}", "ui::kAXModeBasic | ui::AXMode::kFromPlatform);\n  }\n}"),
    text("app", "ui::kAXModeComplete | ui::AXMode::kFromPlatform);\n  }\n}", "ui::kAXModeComplete | ui::AXMode::kFromPlatform |\n        ui::AXMode::kScreenReader);\n  }\n}"),
    { sides: withAdded(good.sides, "        ui::kAXModeComplete | ui::AXMode::kFromPlatform);") },
    text("app", "now - _systemAssistiveTechnologyAskedAt < base::Seconds(1)) {\n    return NO;", "now - _systemAssistiveTechnologyAskedAt < base::Seconds(1)) {\n    return YES;"),
    text("app", "  _systemAssistiveTechnologyAskedAt = now;\n", ""),
    text("app", "if (NSWorkspace.sharedWorkspace.switchControlEnabled) {\n    return YES;\n  }\n", ""),
    text("app", "domain, &valid) &&\n         valid;", "domain, &valid) ||\n         !valid;"),
    text("app", /\[self enableAccessibilityForAssistiveTechnology\];(\s+return \[super accessibilityRole\];)/, "$1"),
    { sides: withAdded(good.sides, "    [self performSelector:@selector(enableScreenReaderCompleteMode)") },
    { sides: withoutRemoved(good.sides, "[self enableScreenReaderCompleteModeAfterDelay:[value boolValue]];") },
    text("shim", "ScreenReaderSupportMode::kPartial", "ScreenReaderSupportMode::kComplete"),
    text("shim", "(walking.boolValue && !_assistiveTechnologySeen)", "false"),
    text("shim", "  _assistiveTechnologySeen = YES;\n", ""),
    { shimSides: withAdded(good.shimSides, "                chrome::mojom::AppShimScreenReaderSupportMode::kComplete];") },
    text("host", "->CreateScopedModeForProcess(ui::kAXModeBasic |", "->CreateScopedModeForProcess(ui::kAXModeComplete |"),
    text("host", "chrome_browser_application_mac::\n          EnableAccessibilityForAssistiveTechnology();", "process_accessibility_mode_ = nullptr;"),
    { hostSides: withAdded(good.hostSides, "              ui::kAXModeComplete | ui::AXMode::kFromPlatform);") },
    text("container", "if (remote_cocoa::ApplicationBridge::IsOutOfProcessAppShim()) {", "if (false) {"),
    // a walk counts only once a client has touched the application element, and only while there is no tree
    text("container", "  if (walking &&\n      !state->GetAccessibilityMode().has_mode(ui::AXMode::kNativeAPIs)) {\n    return;\n  }\n", ""),
    text("container", "[self webContentsReachedByAssistiveTechnology:YES];", "[self webContentsReachedByAssistiveTechnology:NO];"),
    text("container", "  if (_sonomaAccessibilityRefinementsAreActive) {\n    [self webContentsReachedByAssistiveTechnology:YES];\n  }\n  return nil;", "  return nil;"),
    text("container", "      requested = !walking;", "      requested = YES;"),
    text("container", "state->CreateScopedModeForProcess(\n      ui::kAXModeBasic | ui::AXMode::kFromPlatform);", "state->CreateScopedModeForProcess(\n      ui::kAXModeComplete | ui::AXMode::kFromPlatform);"),
    text("container", "    [self webContentsReachedByAssistiveTechnology:NO];\n  }\n\n  return NSAccessibilityScrollAreaRole;", "  }\n\n  return NSAccessibilityScrollAreaRole;"),
    text("delegate", 'maybe_enable("SonomaAccessibilityActivationRefinements",', 'maybe_enable("Other",'),
    text("delegate", "#if BUILDFLAG(IS_MAC)", "#if BUILDFLAG(IS_WIN)"),
  ]) {
    assert.throws(() => assertEnhancedUiIsNotAScreenReader({ ...good, ...mutation }), assert.AssertionError, JSON.stringify(mutation).slice(0, 300));
  }
});

// A browser that stops answering the accessibility judge (it exited, its CDP connection closed, it hangs) is no
// verdict. A request left pending instead keeps nothing alive in Node, which then exits 0 with no report.
test("the accessibility judge's requests to a browser that is gone fail instead of staying pending", async () => {
  const profile = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ax-judge-test-"));
  try {
    fs.writeFileSync(path.join(profile, "DevToolsActivePort"), "1\n/devtools/browser/x");
    const open = async (options) => {
      const socket = { sent: [], send(text) { this.sent.push(JSON.parse(text)); }, close() {} };
      const opening = Cdp.open(profile, Date.now() + 5000, { connect: () => socket, ...options });
      await new Promise((r) => setImmediate(r));
      socket.onopen();
      return { socket, cdp: await opening };
    };
    const answer = (socket, result) => socket.onmessage({ data: JSON.stringify({ id: socket.sent.at(-1).id, result }) });

    // answered once, then the browser exits: the request in flight and every later one are errors
    for (const end of ["onclose", "onerror"]) {
      const { socket, cdp } = await open();
      const version = cdp.send("Browser.getVersion");
      answer(socket, { product: "Mock/1" });
      assert.deepEqual(await version, { product: "Mock/1" });
      const targets = cdp.send("Target.getTargets");
      socket[end]();
      await assert.rejects(targets, (e) => e instanceof Unjudged && /CDP connection (closed|failed) with Target\.getTargets unanswered/.test(e.message));
      await assert.rejects(cdp.send("Browser.close"), (e) => e instanceof Unjudged && /before Browser\.close/.test(e.message));
    }
    // a browser that hangs
    {
      const { cdp } = await open({ timeout: 30 });
      await assert.rejects(cdp.send("Target.getTargets"), (e) => e instanceof Unjudged && /did not answer Target\.getTargets/.test(e.message));
    }
    // a socket that throws on send
    {
      const { socket, cdp } = await open();
      socket.send = () => { throw new Error("socket is closing"); };
      await assert.rejects(cdp.send("Target.getTargets"), (e) => e instanceof Unjudged && /could not send Target\.getTargets/.test(e.message));
    }
    // a connection that closes before it opened, and a browser that exits before it has an endpoint
    {
      const socket = { send() {}, close() {} };
      const opening = Cdp.open(profile, Date.now() + 5000, { connect: () => socket });
      await new Promise((r) => setImmediate(r));
      socket.onclose();
      await assert.rejects(opening, (e) => e instanceof Unjudged && /before the connection opened/.test(e.message));
      fs.rmSync(path.join(profile, "DevToolsActivePort"));
      await assert.rejects(Cdp.open(profile, Date.now() + 5000, { alive: () => false }), (e) => e instanceof Unjudged && /exited before it wrote DevToolsActivePort/.test(e.message));
    }
  } finally {
    fs.rmSync(profile, { recursive: true, force: true });
  }
});

// The whole judge against a host that answers its first request and exits 19 (macOS: the judge compiles an
// Objective-C helper before it launches anything). No verdict: exit 2, said so, and the report says NOT JUDGED.
test("the accessibility judge gives no verdict on a host that exits after its first answer", { skip: process.platform !== "darwin" }, () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ax-judge-mock-"));
  try {
    const host = path.join(dir, "mock-host");
    fs.writeFileSync(host, `#!/usr/bin/env node
const crypto = require("node:crypto"), fs = require("node:fs"), http = require("node:http"), path = require("node:path");
const profile = process.argv.find((a) => a.startsWith("--user-data-dir=")).slice("--user-data-dir=".length);
const server = http.createServer();
server.on("upgrade", (req, socket) => {
  const accept = crypto.createHash("sha1").update(req.headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
  socket.write("HTTP/1.1 101 Switching Protocols\\r\\nUpgrade: websocket\\r\\nConnection: Upgrade\\r\\nSec-WebSocket-Accept: " + accept + "\\r\\n\\r\\n");
  let frames = 0;
  socket.on("data", (frame) => {
    if (++frames > 1) process.exit(19);
    const length = frame[1] & 127, mask = frame.subarray(2, 6), text = Buffer.from(frame.subarray(6, 6 + length).map((b, i) => b ^ mask[i % 4])).toString();
    const reply = Buffer.from(JSON.stringify({ id: JSON.parse(text).id, result: { product: "Mock/1" } }));
    socket.write(Buffer.concat([Buffer.from([0x81, reply.length]), reply]));
  });
});
server.listen(0, "127.0.0.1", () => fs.writeFileSync(path.join(profile, "DevToolsActivePort"), server.address().port + "\\n/devtools/browser/mock"));
`, { mode: 0o755 });
    const report = path.join(dir, "report.json");
    fs.writeFileSync(report, JSON.stringify({ verdict: "PASS" }));
    let exit = 0, stderr = "";
    try {
      execFileSync(process.execPath, [path.join(root, "engine/scripts/e2e-ax-activation.mjs"), "--app", host, "--observe", "1", "--json", report], { stdio: "pipe", timeout: 120000 });
    } catch (e) {
      exit = e.status;
      stderr = String(e.stderr);
    }
    assert.equal(exit, 2, stderr);
    assert.match(stderr, /NOT JUDGED: the browser's CDP connection (closed|failed) with Target\.getTargets unanswered; the browser had exited \(exit 19, signal null\)/);
    const written = JSON.parse(fs.readFileSync(report, "utf8"));
    assert.equal(written.verdict, "NOT JUDGED");
    assert.match(written.error, /Target\.getTargets unanswered/);
    assert.equal(written.browser, "Mock/1");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// A stand-in for a browser with the judge's library in it: it answers the CDP requests and the library's commands
// the judge makes up to level 2, as $ZAN_AX_MOCK says. What must make the judge fail or give no verdict: a browser
// the set does nothing to, requests that raise, a state that leaves a mode out, a system signal nobody turned on.
const MOCK_BROWSER = String.raw`#!/usr/bin/env node
const crypto = require("node:crypto"), fs = require("node:fs"), http = require("node:http"), path = require("node:path");
const scenario = process.env.ZAN_AX_MOCK, dir = process.env.ZAN_AX_JUDGE_DIR;
const profile = process.argv.find((a) => a.startsWith("--user-data-dir=")).slice("--user-data-dir=".length);
const url = process.argv[process.argv.length - 1];
const on = { native: scenario === "nosignal", web: scenario === "nosignal", text: false, extendedProperties: false, screenReader: false, html: false };
let enhanced = false;
const state = () => {
  const d = { ...on, detectedATName: "None", isScreenReaderActive: false, pages: [{ url, a11yMode: (on.native ? 1 : 0) | (on.web ? 2 : 0) }] };
  if (scenario === "nomode") delete d.web;
  return JSON.stringify(d);
};
const evaluate = (e) => e.includes("targets-data.json") ? state() : e.includes("hasFocus") ? '{"visibility":"hidden","hasFocus":false,"active":"INPUT"}'
  : e.includes("screenX") ? '{"x":10,"y":10}' : e.includes("readyState") ? true : e.includes("visibilityState") ? "hidden" : null;
const cdp = (m) => m.method === "Browser.getVersion" ? { product: "Mock/1" }
  : m.method === "Target.getTargets" ? { targetInfos: [{ type: "page", targetId: "page", url }] }
  : m.method === "Target.attachToTarget" ? { sessionId: m.params.targetId }
  : m.method === "Target.createTarget" ? { targetId: "state" }
  : m.method === "Runtime.evaluate" ? { result: { value: evaluate(m.params.expression) } } : {};
const command = (a) => {
  if (a[0] === "front") return { frontmost: true, locked: false };
  if (a[0] === "read") return { settable: true, was: enhanced };
  if (a[0] === "write") { enhanced = true; if (scenario !== "deaf") on.native = true; return {}; }
  if (a[0] === "isp") return scenario === "raises" ? { exception: "mock" } : { applicationRole: "AXApplication", applicationFocus: { reachedContainer: 0 } };
  if (a[0] === "focus") return { asked: "the application", returned: false, reachedContainer: 0 };
  if (a[0] === "signals") return { switchControl: false, voiceControl: false };
  return {};
};
setInterval(() => {
  const file = path.join(dir, "cmd");
  if (!fs.existsSync(file)) return;
  const a = fs.readFileSync(file, "utf8").split(" ");
  fs.rmSync(file);
  fs.writeFileSync(path.join(dir, "res.tmp"), JSON.stringify(command(a)));
  fs.renameSync(path.join(dir, "res.tmp"), path.join(dir, "res"));
}, 20);
const server = http.createServer();
server.on("upgrade", (req, socket) => {
  const accept = crypto.createHash("sha1").update(req.headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
  socket.write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + accept + "\r\n\r\n");
  let pending = Buffer.alloc(0);
  socket.on("data", (chunk) => {
    pending = Buffer.concat([pending, chunk]);
    for (;;) {
      if (pending.length < 2) return;
      let length = pending[1] & 127, at = 2;
      if (length === 126) { if (pending.length < 4) return; length = pending.readUInt16BE(2); at = 4; }
      if (pending.length < at + 4 + length) return;
      const mask = pending.subarray(at, at + 4), opcode = pending[0] & 15;
      const text = Buffer.from(pending.subarray(at + 4, at + 4 + length).map((b, i) => b ^ mask[i % 4])).toString();
      pending = pending.subarray(at + 4 + length);
      if (opcode !== 1) continue;
      const m = JSON.parse(text);
      if (m.method === "Browser.close") process.exit(0);
      const reply = Buffer.from(JSON.stringify({ id: m.id, result: cdp(m) }));
      const head = reply.length < 126 ? Buffer.from([0x81, reply.length]) : Buffer.from([0x81, 126, reply.length >> 8, reply.length & 255]);
      socket.write(Buffer.concat([head, reply]));
    }
  });
});
server.listen(0, "127.0.0.1", () => fs.writeFileSync(path.join(profile, "DevToolsActivePort"), server.address().port + "\n/devtools/browser/mock"));
`;

test("the accessibility judge fails or gives no verdict where a request did not do what a level is about", { skip: process.platform !== "darwin" }, async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ax-judge-mock-"));
  try {
    const host = path.join(dir, "mock-browser");
    fs.writeFileSync(host, MOCK_BROWSER, { mode: 0o755 });
    const judge = (scenario, ...args) => new Promise((resolve) => {
      const report = path.join(dir, `${scenario}.json`);
      execFile(process.execPath, [path.join(root, "engine/scripts/e2e-ax-activation.mjs"), "--app", host, "--in-process", "--json", report, ...args],
        { env: { ...process.env, ZAN_AX_MOCK: scenario }, timeout: 120000 }, (error, stdout, stderr) => {
          resolve({ exit: error ? error.code : 0, stdout, stderr, report: fs.existsSync(report) ? JSON.parse(fs.readFileSync(report, "utf8")) : null });
        });
    });
    const [deaf, raises, nomode, nosignal, forced, nofocus] = await Promise.all([judge("deaf"), judge("raises"), judge("nomode"), judge("nosignal", "--system-signal"),
      judge("forced", "--system-signal", "--", "--force-renderer-accessibility=basic"), judge("nofocus")]);
    // the set that turns nothing on fails level 1 (it used to pass: web contents were off), and the ladder stops there
    assert.equal(deaf.exit, 1, deaf.stdout + deaf.stderr);
    assert.match(deaf.stdout, /FAIL level 1\. AXEnhancedUserInterface and AXManualAccessibility set, 3 s later: native=0 [^\n]*<- native=0 \(expected 1\)/);
    assert.match(deaf.stdout, /levels 2 to 5 not run: level 1 failed/);
    assert.equal(deaf.report.verdict, "FAIL");
    // requests that raise are not rounds of the sequence (ten of them used to read "ok 10/10")
    assert.equal(raises.exit, 2, raises.stdout + raises.stderr);
    assert.match(raises.stdout, /ok   level 1\. AXEnhancedUserInterface and AXManualAccessibility set, 3 s later: native=1 web=0/);
    assert.match(raises.stderr, /NOT JUDGED: "isp" raised in the browser: mock/);
    assert.equal(raises.report.verdict, "NOT JUDGED");
    // a mode the browser does not report is not a mode that is off
    assert.equal(nomode.exit, 2, nomode.stdout + nomode.stderr);
    assert.match(nomode.stderr, /NOT JUDGED: chrome:\/\/accessibility does not say whether "web" is on/);
    // level 4 by hand: web contents already on prove nothing when macOS says neither technology is on, or when the
    // command line turned them on
    assert.equal(nosignal.exit, 2, nosignal.stdout + nosignal.stderr);
    assert.match(nosignal.stderr, /NOT JUDGED: level 4: macOS says neither Switch Control nor Voice Control is on on this machine/);
    assert.equal(forced.exit, 2, forced.stdout + forced.stderr);
    assert.match(forced.stderr, /NOT JUDGED: --force-renderer-accessibility turns the modes on from the command line/);
    // a request for the focused element that never arrives at the page leaves web contents off too: levels 2 and 3a
    // used to read "ok" on it (locked screen, no key window); now neither counts it, and the run cannot end in PASS
    assert.notEqual(nofocus.exit, 0, nofocus.stdout + nofocus.stderr);
    assert.match(nofocus.stdout, /^skip level 3a: the request for the focused element reached the page's container 0 of 3 times/m);
    assert.doesNotMatch(nofocus.stdout, /^ok +level 3a/m);
    assert.deepEqual(nofocus.report.notJudged.map((line) => line.split(":")[0]), ["level 2, the application's focused element", "level 3a"]);
    for (const run of [raises, nomode, nosignal, forced, nofocus]) assert.doesNotMatch(run.stdout, /^PASS/m);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

function assertPackagedGoogleApiKeyContract(source) {
  const flat = squash(source);
  // Replacement point: CreateLeakyApiKeyCacheInstance constructs ApiKeyCache with defaults overridden by packaged_key.
  assert.match(
    flat,
    /ApiKeyCache& CreateLeakyApiKeyCacheInstance\(\) \{ static base::NoDestructor<ApiKeyCache> instance\(\[\]\(\) \{ DefaultApiKeys defaults = GetDefaultApiKeysFromDefinedValues\(\); #if BUILDFLAG\(IS_MAC\) \|\| BUILDFLAG\(IS_WIN\) static const base::NoDestructor<std::string> packaged_key\( ReadPackagedZanGoogleApiKey\(\)\); if \(!packaged_key->empty\(\)\) \{ defaults\.google_api_key = packaged_key->c_str\(\); \} #endif return defaults; \}\(\)\);/,
  );
  // Browser-process-only guard: child processes carry --type and must never read zan-version.json.
  assert.match(
    flat,
    /if \(!base::CommandLine::InitializedForCurrentProcess\(\) \|\| base::CommandLine::ForCurrentProcess\(\)->HasSwitch\("type"\)\) \{ return std::string\(\); \}/,
  );
  // Exact format validation: ^AIza[0-9A-Za-z_-]{35}$ (39 chars, no surrounding whitespace).
  assert.match(
    flat,
    /bool IsValidZanGoogleApiKey\(std::string_view value\) \{ if \(value\.size\(\) != 39 \|\| !value\.starts_with\("AIza"\)\) \{ return false; \} for \(char ch : value\.substr\(4\)\) \{ const bool ok = \(ch >= '0' && ch <= '9'\) \|\| \(ch >= 'A' && ch <= 'Z'\) \|\| \(ch >= 'a' && ch <= 'z'\) \|\| ch == '_' \|\| ch == '-'; if \(!ok\) \{ return false; \} \} return true; \}/,
  );
  assert.match(
    flat,
    /const std::string\* key = dict->FindString\("googleApiKey"\); if \(!key \|\| !IsValidZanGoogleApiKey\(\*key\)\) \{ return std::string\(\); \}/,
  );
  // Windows: another process holding the file open must not hide it (_SH_DENYNO), and children must not inherit the
  // handle ("N"). Elsewhere the mode is only pinned: macOS ignores "e", so nothing is claimed about inheritance there.
  assert.match(
    flat,
    /#if BUILDFLAG\(IS_WIN\)[^#]* FILE\* fp = _wfsopen\(path\.value\(\)\.c_str\(\), L"rbN", _SH_DENYNO\); #else FILE\* fp = std::fopen\(path\.value\(\)\.c_str\(\), "rbe"\); #endif if \(!fp\) \{ return std::string\(\); \}/,
  );
  assert.match(source, /#if BUILDFLAG\(IS_WIN\)\n#include <share\.h>\n#endif\n/);
  // Never cross-layer include chrome/ or content/, never set env vars, never log key values.
  assert.doesNotMatch(source, /#include\s+"(?:chrome|content)\//);
  // No \b on either side: _wputenv_s, SetEnvironmentVariableW, DLOG, PLOG_IF and SCOPED_CRASH_KEY_STRING64 count too.
  assert.doesNotMatch(source, /SetVar|setenv|putenv|SetEnvironmentVariable/);
  assert.doesNotMatch(source, /LOG(?:_[A-Z_]+)?\s*\(|printf|f?puts\s*\(|fwrite|std::c(?:out|err|log)|OutputDebugString/);
  assert.doesNotMatch(source, /crash_?key|base::debug::Alias|DEBUG_ALIAS/i);
}

test("Chromium loads the packaged googleApiKey from zan-version.json once in the browser process", () => {
  assertPackagedGoogleApiKeyContract(postImage("google_apis/google_api_keys.cc"));
});

test("removing googleApiKey format validation, fallback, or browser-process-only guard fails the contract", () => {
  const source = postImage("google_apis/google_api_keys.cc");
  const mutations = [
    // Remove format validation
    source.replace("if (!key || !IsValidZanGoogleApiKey(*key))", "if (!key)"),
    source.replace('value.size() != 39 || !value.starts_with("AIza")', 'value.empty()'),
    // Remove fallback to compile-time default
    source.replace("if (!packaged_key->empty()) {\n      defaults.google_api_key = packaged_key->c_str();\n    }", "defaults.google_api_key = packaged_key->c_str();"),
    // Move reading into child processes (remove or invert --type guard)
    source.replace('base::CommandLine::ForCurrentProcess()->HasSwitch("type")', "false"),
    source.replace('base::CommandLine::ForCurrentProcess()->HasSwitch("type")', '!base::CommandLine::ForCurrentProcess()->HasSwitch("type")'),
    // Drop the character set, in whole or in part
    source.replace(/  for \(char ch : value\.substr\(4\)\) \{[\s\S]*?\n  \}\n/, ""),
    source.replace("if (!ok) {", "if (false) {"),
    source.replace("ch == '_' || ch == '-'", "ch == '_' || ch == '-' || ch == ' '"),
    // Open the file another way (on Windows: exclusively, or inheritably)
    source.replace("_SH_DENYNO)", "_SH_DENYWR)"),
    source.replace('L"rbN"', 'L"rb"'),
    source.replace('"rbe"', '"rb"'),
    // Hand the key to the environment, a log or a crash report
    ...[
      'setenv("GOOGLE_API_KEY", key->c_str(), 1);',
      'putenv(entry);',
      '_wputenv_s(L"GOOGLE_API_KEY", wide.c_str());',
      '::SetEnvironmentVariable(L"GOOGLE_API_KEY", wide.c_str());',
      '::SetEnvironmentVariableW(L"GOOGLE_API_KEY", wide.c_str());',
      'environment->SetVar("GOOGLE_API_KEY", *key);',
      "LOG(ERROR) << *key;",
      "DLOG(INFO) << *key;",
      "PLOG(ERROR) << *key;",
      "VLOG(1) << *key;",
      "DVLOG(1) << *key;",
      "LOG_IF(ERROR, true) << *key;",
      "DLOG_IF(ERROR, true) << *key;",
      'fprintf(stderr, "%s", key->c_str());',
      'std::printf("%s", key->c_str());',
      "std::cerr << *key;",
      'SCOPED_CRASH_KEY_STRING64("zan", "key", *key);',
      "crash_key.Set(*key);",
    ].map((leak) => source.replace("return *key;", `${leak} return *key;`)),
  ];
  for (const mutated of mutations) {
    assert.notEqual(mutated, source);
    assert.throws(() => assertPackagedGoogleApiKeyContract(mutated), assert.AssertionError);
  }
});

test("the Google API key judge distinguishes pass, fail, baseline, and unjudged without leaking the key", () => {
  const fakeKey = "AIza" + "x".repeat(35);
  const otherKey = "AIza" + "y".repeat(35);
  const makeNetLog = (urls) => JSON.stringify({
    constants: { logEventTypes: { URL_REQUEST_START_JOB: 1 } },
    events: urls.map((url) => ({ type: 1, params: { url } })),
  });

  // Packaged key pass
  const reqs = extractGoogleApiRequests(makeNetLog([
    `https://safebrowsing.googleapis.com/v4/threatListUpdates:fetch?key=${fakeKey}&$ct=application/x-protobuf`,
  ]));
  const pass = judgeGoogleApiKey({ requests: reqs, expectKey: fakeKey });
  assert.equal(pass.exit, 0);
  assert.doesNotMatch(JSON.stringify(pass), new RegExp(fakeKey));
  assert.match(pass.passed[0], /AIza\*\*\* \(len=39\)/);

  // Packaged key fail when compile-time default or wrong key is sent
  for (const bad of ["dummytoken", otherKey]) {
    const badReqs = extractGoogleApiRequests(makeNetLog([
      `https://safebrowsing.googleapis.com/v4/threatListUpdates:fetch?key=${bad}`,
    ]));
    const fail = judgeGoogleApiKey({ requests: badReqs, expectKey: fakeKey });
    assert.equal(fail.exit, 1);
    assert.doesNotMatch(JSON.stringify(fail), new RegExp(fakeKey));
    assert.doesNotMatch(JSON.stringify(fail), new RegExp(otherKey));
  }

  // Baseline pass (dummytoken) and baseline fail (AIza key present)
  const baseDummy = judgeGoogleApiKey({
    requests: extractGoogleApiRequests(makeNetLog(["https://safebrowsing.googleapis.com/v4/threatListUpdates:fetch?key=dummytoken"])),
    expectBaseline: true,
  });
  assert.equal(baseDummy.exit, 0);
  const baseFail = judgeGoogleApiKey({
    requests: reqs,
    expectBaseline: true,
  });
  assert.equal(baseFail.exit, 1);

  // Unjudged (exit 2) for every missing-evidence or crash condition
  for (const args of [
    { requests: [], expectKey: fakeKey },
    { requests: [], expectBaseline: true },
    { requests: extractGoogleApiRequests(makeNetLog(["https://safebrowsing.googleapis.com/v4/threatListUpdates:fetch"])), expectKey: fakeKey },
    { requests: extractGoogleApiRequests(makeNetLog(["https://safebrowsing.googleapis.com/v4/threatListUpdates:fetch"])), expectBaseline: true },
    { requests: reqs, expectKey: fakeKey, browserExitedEarly: true },
    { requests: reqs, expectKey: fakeKey, cdpDisconnected: true },
    { requests: reqs, expectKey: fakeKey, timedOut: true },
    { requests: reqs, expectKey: fakeKey, netlogError: "NetLog JSON is unreadable or truncated" },
  ]) {
    const r = judgeGoogleApiKey(args);
    assert.equal(r.exit, 2, JSON.stringify(r));
    assert.deepEqual(r.passed, []);
  }
  assert.throws(() => extractGoogleApiRequests('{"events": ['), /unreadable or truncated/);
  assert.equal(redactKey(fakeKey), "AIza*** (len=39)");
  assert.equal(redactKey(null), "<absent>");
});

test("the Google API key judge takes the expected key from the package only", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-judge-key-"));
  try {
    const file = path.join(dir, "zan-version.json");
    const fakeKey = "AIza" + "x".repeat(35);
    assert.equal(packagedKeyOf(file), "");
    for (const [doc, want] of [
      [{ version: "0" }, ""],
      [{ googleApiKey: fakeKey }, fakeKey],
      [{ googleApiKey: `${fakeKey} ` }, ""],
      [{ googleApiKey: 7 }, ""],
    ]) {
      fs.writeFileSync(file, JSON.stringify(doc));
      assert.equal(packagedKeyOf(file), want);
    }
    fs.writeFileSync(file, `{"googleApiKey":"${fakeKey}"`);
    assert.throws(() => packagedKeyOf(file), (err) => /not readable JSON/.test(err.message) && !err.message.includes(fakeKey));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

function assertGpuCompositingDisabledContract(publicHeader, implHeader, loaderCc, remoteWinCc) {
  assert.match(
    publicHeader,
    /virtual bool IsGpuCompositingDisabled\(\) const \{\s*return false;\s*\}/,
  );
  assert.match(
    implHeader,
    /bool IsGpuCompositingDisabled\(\) const override;/,
  );
  assert.match(
    squash(loaderCc),
    /bool IsWinGpuCompositingDisabled\(\) \{ if \(content::GpuDataManager::Initialized\(\)\) \{ auto\* gpu = content::GpuDataManager::GetInstance\(\); return !gpu \|\| gpu->IsGpuCompositingDisabled\(\); \}/,
  );
  assert.match(
    squash(remoteWinCc),
    /WinGpuState QueryWinGpuState\(gpu::GpuChannelHost\* channel = nullptr\) \{ WinGpuState out; if \(IsWinGpuCompositingDisabled\(\)\) return out;/,
  );
  assert.match(
    squash(remoteWinCc),
    /public content::GpuDataManagerObserver/,
  );
  assert.match(
    squash(remoteWinCc),
    /gpu_data_observation_\.Observe\(gpu\)/,
  );
  assert.match(
    squash(remoteWinCc),
    /void OnGpuInfoUpdate\(\) override \{[^}]*IsWinGpuCompositingDisabled\(\)[^}]*TripPermanentFailure\(\s*WinRemoteFallbackReason::kGpuCompositingUnavailable\)/,
  );
  assert.match(
    squash(remoteWinCc),
    /const WinGpuState gpu_state = QueryWinGpuState\(channel_\.get\(\)\); if \(!gpu_state\.compositing_available\) \{ ApplyDecision\(policy_\.TripPermanentFailure\(\s*WinRemoteFallbackReason::kGpuCompositingUnavailable\)\); return; \}/,
  );
}

test("content::GpuDataManager exposes IsGpuCompositingDisabled for Windows remote UI fallback", () => {
  assertGpuCompositingDisabledContract(
    postImage("content/public/browser/gpu_data_manager.h"),
    postImage("content/browser/gpu/gpu_data_manager_impl.h"),
    overlay("zan_invar_loader.cc"),
    overlay("zan_remote_gpu_win.cc"),
  );
});

test("removing GpuDataManager::IsGpuCompositingDisabled or OnGpuInfoUpdate fallback fails the contract", () => {
  const pubH = postImage("content/public/browser/gpu_data_manager.h");
  const implH = postImage("content/browser/gpu/gpu_data_manager_impl.h");
  const loaderCc = overlay("zan_invar_loader.cc");
  const remoteWinCc = overlay("zan_remote_gpu_win.cc");
  const cases = [
    [pubH.replace("virtual bool IsGpuCompositingDisabled() const { return false; }", ""), implH, loaderCc, remoteWinCc],
    [pubH, implH.replace("bool IsGpuCompositingDisabled() const override;", "bool IsGpuCompositingDisabled() const;"), loaderCc, remoteWinCc],
    [pubH, implH, loaderCc.replace("gpu->IsGpuCompositingDisabled()", "!gpu->HardwareAccelerationEnabled()"), remoteWinCc],
    [pubH, implH, loaderCc, remoteWinCc.replace("if (IsWinGpuCompositingDisabled()) return out;", "")],
    [pubH, implH, loaderCc, remoteWinCc.replace("gpu_data_observation_.Observe(gpu);", "")],
    [pubH, implH, loaderCc, remoteWinCc.replace("void OnGpuInfoUpdate() override {", "void OnGpuInfoUpdateDisabled() {")],
    [pubH, implH, loaderCc, remoteWinCc.replace("if (!gpu_state.compositing_available)", "if (false)")],
  ];
  for (const [p, i, l, r] of cases) {
    assert.ok(p !== pubH || i !== implH || l !== loaderCc || r !== remoteWinCc);
    assert.throws(() => assertGpuCompositingDisabledContract(p, i, l, r), assert.AssertionError);
  }
});

function assertMixedDrmTabHooksContract(prefs, view, cmds) {
  assert.ok(prefs.includes("zan::RegisterDrmTabProfilePrefs(registry);"));
  assert.ok(view.includes("zan::EnsureDrmTabStripObserver("));
  assert.ok(view.includes("zan::NotifyDrmTabBoundsChanged("));

  // P2-3: ReloadInternal routes container reload & FocusPage BEFORE Chromium's
  // new_tab->Focus() so the parked Chromium page never steals focus.
  const reloadBlock = cmds.split("BrowserWindowInterface* OpenEmptyWindow(")[0];
  const reloadGuard =
    "if (zan::DrmTabReload(new_tab, bypass_cache)) {\n" +
    "      if (tab == active_tab && !new_tab->FocusLocationBarByDefault()) {\n" +
    "        zan::DrmTabFocusPage(new_tab);\n" +
    "      }\n" +
    "      continue;\n" +
    "    }";
  assert.ok(reloadBlock.includes(reloadGuard), "missing DrmTabReload + DrmTabFocusPage block");
  inOrder(reloadBlock, reloadGuard, "new_tab->Focus();");

  const canBack = after(cmds, "bool CanGoBack(content::WebContents*");
  inOrder(
    canBack,
    "if (zan::DrmTabCanGoBack(web_contents).value_or(false))",
    "BackWithoutHistory",
  );
  const afterCanBack = after(
    canBack,
    "BackToOpenerController::CanGoBackToOpener(",
  );
  inOrder(
    afterCanBack,
    "if (zan::DrmTabCanGoBack(web_contents).value_or(false))",
    "web_contents->GetController().ShouldEnableBackButton()",
  );

  // P2-4: GoBack non-current-tab disposition guard protects container back
  // unconditionally (even when parked Chromium page has back history), while
  // keeping !CanGoBack() scoped to BackWithoutHistory.
  const goBackBrowser = after(cmds, "void GoBack(BrowserWindowInterface*");
  const goBackGuard =
    "  auto* current = browser->GetTabStripModel()->GetActiveWebContents();\n" +
    "  if (current &&\n" +
    "      disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&\n" +
    "      (zan::DrmTabCanGoBack(current).value_or(false) ||\n" +
    "       (!current->GetController().CanGoBack() &&\n" +
    "        zan::TabLifecycle::BackWithoutHistory(current, false).has_value()))) {\n" +
    "    return;\n" +
    "  }";
  assert.ok(goBackBrowser.includes(goBackGuard), "missing exact GoBack non-current-tab guard");
  inOrder(
    goBackBrowser,
    goBackGuard,
    "GetTabAndRevertIfNecessary(browser, disposition)",
  );
  inOrder(
    goBackBrowser,
    "if (zan::DrmTabGoBack(web_contents))",
    "if (web_contents->GetController().CanGoBack())",
  );

  // Tri-state CanGoForward / ShouldEnableForwardButton: in_container always
  // returns *can_forward (never leaks parked Chromium forward history).
  const triStateForward =
    "  if (auto can_forward = zan::DrmTabCanGoForward(web_contents)) {\n" +
    "    return *can_forward;\n" +
    "  }";
  const canFwdBrowser = after(
    cmds,
    "bool CanGoForward(const BrowserWindowInterface* browser)",
  ).split("bool CanGoForward(content::WebContents*")[0];
  inOrder(
    canFwdBrowser,
    triStateForward,
    "web_contents->GetController().CanGoForward()",
  );
  const canFwdWc = after(
    cmds,
    "bool CanGoForward(content::WebContents*",
  ).split("bool ShouldEnableForwardButton(")[0];
  inOrder(
    canFwdWc,
    triStateForward,
    "web_contents->GetController().CanGoForward()",
  );
  const enableFwd = after(
    cmds,
    "bool ShouldEnableForwardButton(",
  ).split("void GoForward(BrowserWindowInterface*")[0];
  inOrder(
    enableFwd,
    triStateForward,
    "web_contents->GetController().ShouldEnableForwardButton()",
  );

  // P2-4: GoForward non-current-tab disposition guard protects container
  // forward without gating on !current->GetController().CanGoForward().
  const goFwdBrowser = after(
    cmds,
    "void GoForward(BrowserWindowInterface*",
  ).split("void GoForward(content::WebContents*")[0];
  const goFwdGuard =
    "  auto* current = browser->GetTabStripModel()->GetActiveWebContents();\n" +
    "  if (current &&\n" +
    "      disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&\n" +
    "      zan::DrmTabCanGoForward(current).value_or(false)) {\n" +
    "    return;\n" +
    "  }";
  assert.ok(goFwdBrowser.includes(goFwdGuard), "missing exact GoForward non-current-tab guard");
  inOrder(
    goFwdBrowser,
    goFwdGuard,
    "if (zan::DrmTabGoForward(tab->GetContents()))",
  );
  inOrder(
    goFwdBrowser,
    "if (zan::DrmTabGoForward(tab->GetContents()))",
    "tab->GetContents()->GetController().GoForward();",
  );
  const goFwdWc = after(cmds, "void GoForward(content::WebContents*");
  inOrder(
    goFwdWc,
    "if (zan::DrmTabGoForward(web_contents))",
    "web_contents->GetController().GoForward()",
  );
  const stop = after(cmds, "void Stop(BrowserWindowInterface* browser)");
  inOrder(
    stop,
    "zan::DrmTabStop(wc)",
    "browser->GetTabStripModel()->GetActiveWebContents()->Stop()",
  );
}

test("Mixed DRM Tab hooks wire prefs, BrowserView, and commands", () => {
  assertMixedDrmTabHooksContract(
    postImage("chrome/browser/prefs/browser_prefs.cc"),
    postImage("chrome/browser/ui/views/frame/browser_view.cc"),
    postImage("chrome/browser/ui/browser_commands.cc"),
  );
});

test("removing or weakening Mixed DRM Tab command hooks fails the contract", () => {
  const prefs = postImage("chrome/browser/prefs/browser_prefs.cc");
  const view = postImage("chrome/browser/ui/views/frame/browser_view.cc");
  const cmds = postImage("chrome/browser/ui/browser_commands.cc");

  const reloadBlock =
    "    if (zan::DrmTabReload(new_tab, bypass_cache)) {\n" +
    "      if (tab == active_tab && !new_tab->FocusLocationBarByDefault()) {\n" +
    "        zan::DrmTabFocusPage(new_tab);\n" +
    "      }\n" +
    "      continue;\n" +
    "    }";
  const focusBlock =
    "    if (tab == active_tab && !new_tab->FocusLocationBarByDefault()) {\n" +
    "      new_tab->Focus();\n" +
    "    }";
  const triState =
    "  if (auto can_forward = zan::DrmTabCanGoForward(web_contents)) {\n" +
    "    return *can_forward;\n" +
    "  }";
  const weakForward =
    "  if (zan::DrmTabCanGoForward(web_contents).value_or(false)) {\n" +
    "    return true;\n" +
    "  }";
  const replaceNth = (str, needle, repl, nth) => {
    let idx = -1;
    for (let i = 0; i <= nth; i++) {
      idx = str.indexOf(needle, idx + 1);
      assert.ok(idx >= 0, `missing occurrence ${nth} of ${needle}`);
    }
    return str.slice(0, idx) + repl + str.slice(idx + needle.length);
  };

  const cases = [
    [prefs.replace("zan::RegisterDrmTabProfilePrefs(registry);", ""), view, cmds],
    [prefs, view.replace("zan::EnsureDrmTabStripObserver(", "EnsureDrmTabStripObserverDisabled("), cmds],
    [prefs, view.replace("zan::NotifyDrmTabBoundsChanged(", "NotifyDrmTabBoundsChangedDisabled("), cmds],
    // ReloadInternal: swap reload after new_tab->Focus(), drop FocusPage, drop active_tab guard
    [prefs, view, cmds.replace(reloadBlock, "").replace(focusBlock, focusBlock + "\n\n" + reloadBlock)],
    [prefs, view, cmds.replace("zan::DrmTabFocusPage(new_tab);", "")],
    [prefs, view, cmds.replace("if (tab == active_tab && !new_tab->FocusLocationBarByDefault()) {\n        zan::DrmTabFocusPage(new_tab);", "if (true) {\n        zan::DrmTabFocusPage(new_tab);")],
    // CanGoBack / ShouldEnableBackButton
    [prefs, view, replaceNth(cmds, "if (zan::DrmTabCanGoBack(web_contents).value_or(false))", "if (false)", 0)],
    [prefs, view, replaceNth(cmds, "if (zan::DrmTabCanGoBack(web_contents).value_or(false))", "if (false)", 1)],
    // GoBack non-current-tab guard mutations
    [prefs, view, cmds.replace(
      "  if (current &&\n      disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&\n      (zan::DrmTabCanGoBack(current).value_or(false) ||",
      "  if (current &&\n      (zan::DrmTabCanGoBack(current).value_or(false) ||",
    )],
    [prefs, view, cmds.replace(
      "      (zan::DrmTabCanGoBack(current).value_or(false) ||\n       (!current->GetController().CanGoBack() &&\n        zan::TabLifecycle::BackWithoutHistory(current, false).has_value()))) {",
      "      !current->GetController().CanGoBack() &&\n      (zan::DrmTabCanGoBack(current).value_or(false) ||\n       zan::TabLifecycle::BackWithoutHistory(current, false).has_value())) {",
    )],
    [prefs, view, cmds.replace(
      "       (!current->GetController().CanGoBack() &&\n        zan::TabLifecycle::BackWithoutHistory(current, false).has_value()))) {",
      "       zan::TabLifecycle::BackWithoutHistory(current, false).has_value())) {",
    )],
    // GoBack(WebContents*)
    [prefs, view, cmds.replace("if (zan::DrmTabGoBack(web_contents))", "if (false)")],
    // CanGoForward (both overloads) and ShouldEnableForwardButton tri-state weakened
    [prefs, view, replaceNth(cmds, triState, weakForward, 0)],
    [prefs, view, replaceNth(cmds, triState, weakForward, 1)],
    [prefs, view, replaceNth(cmds, triState, weakForward, 2)],
    // GoForward non-current-tab guard mutations
    [prefs, view, cmds.replace(
      "  if (current &&\n      disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&\n      zan::DrmTabCanGoForward(current).value_or(false)) {",
      "  if (current &&\n      zan::DrmTabCanGoForward(current).value_or(false)) {",
    )],
    [prefs, view, cmds.replace(
      "  if (current &&\n      disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&\n      zan::DrmTabCanGoForward(current).value_or(false)) {",
      "  if (current &&\n      disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&\n      !current->GetController().CanGoForward() &&\n      zan::DrmTabCanGoForward(current).value_or(false)) {",
    )],
    // GoForward(BrowserWindowInterface*) & GoForward(WebContents*) & Stop
    [prefs, view, cmds.replace("if (zan::DrmTabGoForward(tab->GetContents()))", "if (false)")],
    [prefs, view, cmds.replace(
      "    if (zan::DrmTabGoForward(tab->GetContents())) {\n" +
      "      return;\n" +
      "    }\n" +
      "    tab->GetContents()->GetController().GoForward();",
      "    tab->GetContents()->GetController().GoForward();\n" +
      "    if (zan::DrmTabGoForward(tab->GetContents())) {\n" +
      "      return;\n" +
      "    }",
    )],
    [prefs, view, cmds.replace("if (zan::DrmTabGoForward(web_contents))", "if (false)")],
    [prefs, view, cmds.replace("zan::DrmTabStop(wc)", "false")],
  ];

  assert.ok(cases.length >= 18);
  for (const [p, v, c] of cases) {
    assert.ok(p !== prefs || v !== view || c !== cmds);
    assert.throws(() => assertMixedDrmTabHooksContract(p, v, c), assert.AssertionError);
  }
});

function assertDrmEmeFailureSignalContract(
  observerHdr,
  binders,
  proxyH,
  proxyCc,
  metricsH,
  metricsCc,
  helperH,
  helperCc,
) {
  // 1. EligibleDrmEmeWebContents enforces active, live (non-crashed), non-ad,
  // primary-page, observer-attached, and same-site subframe guards; Notify copies callback.
  const eligible = squash(after(observerHdr, "EligibleDrmEmeWebContents("));
  inOrder(
    eligible,
    "!rfh || !rfh->IsActive() || !rfh->IsRenderFrameLive() || rfh->IsAdFrame()",
    "HasDrmEmeObserverHost(wc)",
  );
  inOrder(eligible, "HasDrmEmeObserverHost(wc)", "rfh->GetOutermostMainFrame() != primary_main");
  inOrder(
    eligible,
    "frame_origin.opaque() || main_origin.opaque()",
    "net::SchemefulSite(frame_origin) != net::SchemefulSite(main_origin)",
  );
  const notify = after(observerHdr, "void NotifyDrmEmeObserver(");
  inOrder(notify, "auto cb = host->on_signal;", "cb.Run(signal);");

  // 2. browser_interface_binders replaces RenderFrameHostImpl binding with
  // BindZanMediaMetricsProvider, preserving full upstream parity (save_stats_cb,
  // is_shutting_down_cb, auto_pip_reason_cb, incognito, top_frame, source_id)
  // and capturing navigation serial on kStarted.
  assert.ok(binders.includes('#include "content/public/browser/zan_drm_eme_observer.h"'));
  assert.ok(binders.includes("map->Add<media::mojom::MediaMetricsProvider>(&BindZanMediaMetricsProvider);"));
  const binderFn = squash(after(binders, "void BindZanMediaMetricsProvider(").split("template <auto Method")[0]);
  assert.ok(
    binderFn.includes(
      "save_stats_cb = rfh->GetSiteInstance() ->GetBrowserContext() ->GetVideoDecodePerfHistory() ->GetSaveCallback();",
    ),
    "save_stats_cb parity",
  );
  assert.ok(
    binderFn.includes(
      "if (GetContentClient()->browser()->IsShuttingDown()) { return true; } return !weak_rfh || weak_rfh->GetLifecycleState() == RenderFrameHost::LifecycleState::kPendingDeletion;",
    ),
    "is_shutting_down_cb parity",
  );
  assert.ok(
    binderFn.includes("return weak_rfh->delegate()->GetAutoPipInfo().auto_pip_reason;"),
    "auto_pip_reason_cb parity",
  );
  assert.ok(
    binderFn.includes(
      "GetUserBrowserContext(*rfh)->IsOffTheRecord() ? media::MediaMetricsProvider::BrowsingMode::kIncognito : media::MediaMetricsProvider::BrowsingMode::kNormal",
    ),
    "incognito parity",
  );
  assert.ok(
    binderFn.includes(
      "rfh->IsOutermostMainFrame() ? media::MediaMetricsProvider::FrameStatus::kTopFrame : media::MediaMetricsProvider::FrameStatus::kNotTopFrame",
    ),
    "top_frame parity",
  );
  assert.ok(
    binderFn.includes(
      "rfh->GetPage().last_main_document_source_id(), std::move(save_stats_cb), std::move(is_shutting_down_cb), std::move(auto_pip_reason_cb), std::move(receiver), std::move(eme_signal_cb)",
    ),
    "Create() argument parity",
  );
  inOrder(binderFn, "zan::EligibleDrmEmeWebContents(RenderFrameHost::FromID(rfh_id))", "zan::GetDrmEmeNavigationSerial(wc)");
  inOrder(binderFn, "if (*captured_serial == 0)", "zan::NotifyDrmEmeObserver(wc, signal)");
  for (const kind of ["kPipelineError", "kWaitingForKeyStalled", "kWaitingForKeyTeardown", "kPlaybackHealthy"]) {
    assert.ok(binderFn.includes(`zan::DrmEmeSignalKind::${kind}`), kind);
  }

  // 3. MediaInterfaceProxy wraps CreateCdm once, invokes original_cb before
  // forwarding full kCdmCreationResult (cdm_created + status_code) to Zan
  // policy (no status-code branching in patch), and retries via CreateCdmInternal.
  assert.ok(proxyH.includes("void CreateCdmInternal("));
  const createCdm = squash(
    after(proxyCc, "void MediaInterfaceProxy::CreateCdm(").split("void MediaInterfaceProxy::CreateCdmInternal(")[0],
  );
  inOrder(createCdm, "zan::EligibleDrmEmeWebContents(&render_frame_host())", "zan::GetDrmEmeNavigationSerial(wc)");
  inOrder(createCdm, "const bool cdm_created = static_cast<bool>(receiver);", "std::move(original_cb)");
  inOrder(createCdm, "std::move(original_cb)", "zan::DrmEmeSignalKind::kCdmCreationResult");
  inOrder(createCdm, "signal.status_code = static_cast<int>(status);", "signal.cdm_created = cdm_created;");
  inOrder(createCdm, "zan::NotifyDrmEmeObserver(target_wc, signal);", "CreateCdmInternal(cdm_config, std::move(create_cdm_cb));");
  const onCdmCreated = after(proxyCc, "void MediaInterfaceProxy::CreateCdmInternal(");
  assert.ok(onCdmCreated.includes("CreateCdmInternal(cdm_config, std::move(callback));"));
  assert.ok(!onCdmCreated.includes("CreateCdm(cdm_config, std::move(callback));"));

  // 4. MediaMetricsProvider uses 6s stall timeout, single-source waiting-for-key
  // gate excluding has_ever_played, emits teardown BEFORE IsInitialized/UKM
  // early return, guards media_info_ in OnError, and reports healthy playback
  // ONLY on SetHaveEnough and SetTimeToFirstFrame (never SetHasPlayed).
  assert.ok(metricsH.includes("EmeSignalCallback eme_signal_cb = base::NullCallback()"));
  assert.ok(metricsCc.includes("constexpr base::TimeDelta kEmeWaitingForKeyStallTimeout = base::Seconds(6);"));
  const canReport = squash(
    after(metricsCc, "bool MediaMetricsProvider::CanReportWaitingForKeyFailure() const {")
      .split("MediaMetricsProvider::EmeSignal MediaMetricsProvider::BuildEmeSignal(")[0],
  );
  assert.ok(
    canReport.includes(
      "eme_observed_ && !eme_stall_reported_ && eme_signal_cb_ && uma_info_.is_eme && has_waiting_for_key_ && !uma_info_.has_reached_have_enough && time_to_first_frame_ == kNoTimestamp && (!media_info_.has_value() || media_info_->media_stream_type == mojom::MediaStreamType::kNone)",
    ),
    "CanReportWaitingForKeyFailure gate",
  );
  assert.ok(!canReport.includes("has_ever_played"), "has_ever_played must not block waiting-for-key");
  const startTimer = squash(
    after(metricsCc, "void MediaMetricsProvider::MaybeStartWaitingForKeyTimer() {")
      .split("void MediaMetricsProvider::OnWaitingForKeyStallTimeout()")[0],
  );
  inOrder(startTimer, "!CanReportWaitingForKeyFailure()", "waiting_for_key_timer_.Start( FROM_HERE, kEmeWaitingForKeyStallTimeout,");
  const onTimeout = squash(
    after(metricsCc, "void MediaMetricsProvider::OnWaitingForKeyStallTimeout() {")
      .split("void MediaMetricsProvider::NotifyEmePlaybackHealthy()")[0],
  );
  inOrder(onTimeout, "!CanReportWaitingForKeyFailure()", "EmeSignalKind::kWaitingForKeyStalled");
  const dtor = after(metricsCc, "MediaMetricsProvider::~MediaMetricsProvider()").split("if (!IsInitialized())")[0];
  assert.ok(dtor.includes("waiting_for_key_timer_.Stop();"));
  assert.ok(dtor.includes("CanReportWaitingForKeyFailure()"));
  assert.ok(dtor.includes("EmeSignalKind::kWaitingForKeyTeardown"));
  assert.ok(dtor.includes("uma_info_.last_pipeline_status == PIPELINE_OK"));
  const onError = after(metricsCc, "uma_info_.last_pipeline_status = status.code();").split("void MediaMetricsProvider::OnFallback(")[0];
  inOrder(onError, "!media_info_.has_value() ||", "EmeSignalKind::kPipelineError");
  assert.ok(!metricsCc.includes("has_ever_played"), "has_ever_played must not appear in MediaMetricsProvider patch hunks");
  assert.ok(!metricsCc.includes("SetHasPlayed"), "SetHasPlayed must stay unpatched (must not emit kPlaybackHealthy)");
  for (const pair of [
    "uma_info_.has_reached_have_enough = true;\n  NotifyEmePlaybackHealthy();",
    "time_to_first_frame_ = elapsed;\n  NotifyEmePlaybackHealthy();",
  ]) {
    assert.ok(metricsCc.includes(pair), pair);
  }

  // 5. ZanDrmTabHelper owns observer lifecycle, resets serial/cancels pending
  // failure on navigation/hide/detach/destroy (including YouTube media scope
  // switches), preserves one-shot failures across hide->show, and reports with
  // controller_->navigation_serial().
  assert.ok(helperH.includes("DrmEmeDeferredFailureState deferred_eme_failure_;"));
  assert.ok(helperCc.includes("SetDrmEmeObserverHost("));
  assert.ok(helperCc.includes("ClearDrmEmeObserverHost(web_contents());"));
  const handleShown = squash(
    after(helperCc, "void ZanDrmTabHelper::HandleShownChanged(bool shown) {")
      .split("void ZanDrmTabHelper::OnDrmEmeSignal(")[0],
  );
  inOrder(
    handleShown,
    "if (!shown) { eme_defer_timer_.Stop(); deferred_eme_failure_.StashPendingOnHidden(); }",
    "TakeHiddenOnShown(eme_signal_serial_)",
  );
  inOrder(handleShown, "TakeHiddenOnShown(eme_signal_serial_)", "else { CancelPendingEmeFailure(); }");
  const setActive = after(helperCc, "void ZanDrmTabHelper::SetActiveInStrip(").split("void ZanDrmTabHelper::DidStartNavigation(")[0];
  assert.ok(setActive.includes("HandleShownChanged(*next);"));
  const onVis = after(helperCc, "void ZanDrmTabHelper::OnVisibilityChanged(").split("void ZanDrmTabHelper::WebContentsDestroyed(")[0];
  assert.ok(onVis.includes("HandleShownChanged(*next);"));
  const didFinish = squash(
    after(helperCc, "void ZanDrmTabHelper::DidFinishNavigation(").split("void ZanDrmTabHelper::DidUpdateAudioMutingState(")[0],
  );
  inOrder(
    didFinish,
    "const std::string next_media_scope = ComputeProtectedMediaScope(GurlToDrmUrl(handle->GetURL()));",
    "ShouldResetDrmEmeSerialOnNavigation( handle->IsSameDocument(), eme_last_origin_and_path_, next_origin_and_path, eme_last_media_scope_, next_media_scope)",
  );
  inOrder(didFinish, "ShouldResetDrmEmeSerialOnNavigation(", "CancelPendingEmeFailure();");
  inOrder(didFinish, "CancelPendingEmeFailure();", "eme_last_media_scope_ = next_media_scope;");
  const onDetach = after(helperCc, "void ZanDrmTabHelper::OnDetachingFromWindow(").split("std::unique_ptr<DrmContainerHost>")[0];
  assert.ok(onDetach.includes("CancelPendingEmeFailure();"));
  const onSignal = after(helperCc, "void ZanDrmTabHelper::OnDrmEmeSignal(").split("void ZanDrmTabHelper::OnDeferredEmeFailureFired(")[0];
  inOrder(onSignal, "controller_->state() != DrmTabState::kChromium", "EvaluateDrmEmeSignal(input)");
  inOrder(onSignal, "DrmEmeSignalDecision::kDeferUntilShown", "DrmEmeSignalDecision::kDeferFailure");
  inOrder(onSignal, "DrmEmeSignalDecision::kDeferFailure", "DrmEmeSignalDecision::kReportNow");
  assert.ok(onSignal.includes("OnEmePlaybackFailure(controller_->navigation_serial());"), "OnDrmEmeSignal reports controller serial");
  const onDeferred = after(helperCc, "void ZanDrmTabHelper::OnDeferredEmeFailureFired(").split("void ZanDrmTabHelper::OnPrefsChanged(")[0];
  assert.ok(onDeferred.includes("OnEmePlaybackFailure(controller_->navigation_serial());"), "OnDeferredEmeFailureFired reports controller serial");
}

test("browser-side EME failure hooks wire MediaInterfaceProxy and MediaMetricsProvider into ZanDrmTabHelper", () => {
  assertDrmEmeFailureSignalContract(
    fs.readFileSync(path.join(root, "engine/overlay/content/public/browser/zan_drm_eme_observer.h"), "utf8"),
    postImage("content/browser/browser_interface_binders.cc"),
    postImage("content/browser/media/media_interface_proxy.h"),
    postImage("content/browser/media/media_interface_proxy.cc"),
    postImage("media/mojo/services/media_metrics_provider.h"),
    postImage("media/mojo/services/media_metrics_provider.cc"),
    overlay("zan_drm_tab_helper.h"),
    overlay("zan_drm_tab_helper.cc"),
  );
});

test("weakening EME frame eligibility, binder parity, stall gates, or helper cancellation fails the contract", async () => {
  const observerHdr = fs.readFileSync(path.join(root, "engine/overlay/content/public/browser/zan_drm_eme_observer.h"), "utf8");
  const binders = postImage("content/browser/browser_interface_binders.cc");
  const proxyH = postImage("content/browser/media/media_interface_proxy.h");
  const proxyCc = postImage("content/browser/media/media_interface_proxy.cc");
  const metricsH = postImage("media/mojo/services/media_metrics_provider.h");
  const metricsCc = postImage("media/mojo/services/media_metrics_provider.cc");
  const helperH = overlay("zan_drm_tab_helper.h");
  const helperCc = overlay("zan_drm_tab_helper.cc");

  const cases = [
    // 0: Drop live-frame check in EligibleDrmEmeWebContents (crashed renderer false positive)
    [observerHdr.replace("!rfh->IsRenderFrameLive() ||", ""), binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc],
    // 1: Drop ad check in EligibleDrmEmeWebContents
    [observerHdr.replace("rfh->IsAdFrame()", "false"), binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc],
    // 2: Drop same-site check in EligibleDrmEmeWebContents
    [observerHdr.replace("net::SchemefulSite(frame_origin) != net::SchemefulSite(main_origin)", "false"), binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc],
    // 3: Drop reentrancy callback copy in NotifyDrmEmeObserver
    [observerHdr.replace("auto cb = host->on_signal;\n    cb.Run(signal);", "host->on_signal.Run(signal);"), binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc],
    // 4: Drop BindZanMediaMetricsProvider registration
    [observerHdr, binders.replace("&BindZanMediaMetricsProvider", "&RenderFrameHostImpl::BindMediaMetricsProviderReceiver"), proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc],
    // 5: Binder incognito hardcoded kNormal
    [observerHdr, binders.replace("media::MediaMetricsProvider::BrowsingMode::kIncognito", "media::MediaMetricsProvider::BrowsingMode::kNormal"), proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc],
    // 6: Binder is_shutting_down inverted
    [observerHdr, binders.replace("if (GetContentClient()->browser()->IsShuttingDown()) {\n          return true;", "if (GetContentClient()->browser()->IsShuttingDown()) {\n          return false;"), proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc],
    // 7: Binder top_frame hardcoded kTopFrame
    [observerHdr, binders.replace("media::MediaMetricsProvider::FrameStatus::kNotTopFrame", "media::MediaMetricsProvider::FrameStatus::kTopFrame"), proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc],
    // 8: Binder drops save_stats_cb
    [observerHdr, binders.replace("->GetSaveCallback();", ";"), proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc],
    // 9: Binder drops auto_pip_reason_cb
    [observerHdr, binders.replace("->GetAutoPipInfo().auto_pip_reason;", "->GetAutoPipInfo();"), proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc],
    // 10: Retry calls CreateCdm instead of CreateCdmInternal (double-wrap bug)
    [observerHdr, binders, proxyH, proxyCc.replace("CreateCdmInternal(cdm_config, std::move(callback));", "CreateCdm(cdm_config, std::move(callback));"), metricsH, metricsCc, helperH, helperCc],
    // 11: Notify Zan BEFORE invoking original_cb in CreateCdm
    [observerHdr, binders, proxyH, proxyCc.replace(
      "std::move(original_cb)\n                .Run(std::move(receiver), std::move(cdm_context), status);",
      "// moved",
    ).replace(
      "zan::NotifyDrmEmeObserver(target_wc, signal);",
      "zan::NotifyDrmEmeObserver(target_wc, signal);\n              std::move(original_cb).Run(std::move(receiver), std::move(cdm_context), status);",
    ), metricsH, metricsCc, helperH, helperCc],
    // 12: Drop cdm_created forwarding in CreateCdm
    [observerHdr, binders, proxyH, proxyCc.replace("signal.cdm_created = cdm_created;", ""), metricsH, metricsCc, helperH, helperCc],
    // 13: Change stall timeout from 6s to 0s
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc.replace("base::Seconds(6)", "base::Seconds(0)"), helperH, helperCc],
    // 14: Drop playback-progress gate from CanReportWaitingForKeyFailure
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc.replace("!uma_info_.has_reached_have_enough &&", ""), helperH, helperCc],
    // 15: Re-introduce has_ever_played gating in CanReportWaitingForKeyFailure
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc.replace("!uma_info_.has_reached_have_enough &&", "!uma_info_.has_ever_played && !uma_info_.has_reached_have_enough &&"), helperH, helperCc],
    // 16: Move teardown emission after IsInitialized() early return (skipped when UKM null)
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc.replace("EmeSignalKind::kWaitingForKeyTeardown", "EmeSignalKind::kStarted"), helperH, helperCc],
    // 17: Remove media_info_.has_value() null-safety guard in OnError
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc.replaceAll("!media_info_.has_value() ||", ""), helperH, helperCc],
    // 18: Remove NotifyEmePlaybackHealthy from SetHaveEnough
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc.replace("uma_info_.has_reached_have_enough = true;\n  NotifyEmePlaybackHealthy();", "uma_info_.has_reached_have_enough = true;"), helperH, helperCc],
    // 19: Remove kChromium state guard in ZanDrmTabHelper::OnDrmEmeSignal
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc.replace("controller_->state() != DrmTabState::kChromium", "false")],
    // 20: Remove CancelPendingEmeFailure on committed navigation
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc.replace("++eme_signal_serial_;\n    CancelPendingEmeFailure();", "++eme_signal_serial_;")],
    // 21: Remove timer stop on tab hide
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc.replace("eme_defer_timer_.Stop();\n    deferred_eme_failure_.StashPendingOnHidden();", "")],
    // 22: Drop protected media scope from DidFinishNavigation reset check
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc.replace("ComputeProtectedMediaScope(GurlToDrmUrl(handle->GetURL()))", "std::string()")],
    // 23: Report signal.navigation_serial instead of controller_->navigation_serial()
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc.replace("OnEmePlaybackFailure(controller_->navigation_serial());", "OnEmePlaybackFailure(signal.navigation_serial);")],
    // 24: Remove ClearDrmEmeObserverHost
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc.replaceAll("ClearDrmEmeObserverHost(web_contents());", "")],
    // 25: Drop eme_last_media_scope_ update after DidFinishNavigation check
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc.replace("eme_last_media_scope_ = next_media_scope;", "")],
    // 26: Pass stale eme_last_media_scope_ as both prev and next scope
    [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc.replace("eme_last_media_scope_, next_media_scope)", "eme_last_media_scope_, eme_last_media_scope_)")],
  ];

  const baseline = [observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc];
  assert.ok(cases.length >= 25);
  for (let i = 0; i < cases.length; i++) {
    const args = cases[i];
    assert.ok(args.some((v, j) => v !== baseline[j]), `case ${i} was a no-op mutation`);
    assert.throws(() => assertDrmEmeFailureSignalContract(...args), assert.AssertionError, `case ${i} did not fail contract`);
  }

  // Verify upstream read-only drift guard catches changes in RenderFrameHostImpl's
  // BindMediaMetricsProviderReceiver or CreateAutoPipReasonCallback.
  const { verifyChildProbeBinding, childProbeSources } = await import("./verify-child-probe-binding.mjs");
  assert.ok(childProbeSources.includes("content/browser/renderer_host/render_frame_host_impl.cc"));
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-eme-ro-"));
  try {
    const seed = {
      "content/gpu/gpu_child_thread.cc": "ExposeInterfacesToBrowser(std::move(binders));",
      "content/child/child_thread_impl.cc": "ExposeChildInterfacesToBrowser(GetIOTaskRunner(),IsInBrowserProcess(),&binders);",
      "content/child/browser_exposed_child_interfaces.cc": "binders->Add<mojom::SyntheticTrialConfiguration>(&ChildProcessSyntheticTrialSyncer::Create,base::SequencedTaskRunner::GetCurrentDefault());",
      "content/child/child_process_synthetic_trial_syncer.cc": "mojo::MakeSelfOwnedReceiver(std::make_unique<ChildProcessSyntheticTrialSyncer>(),std::move(receiver));",
      "content/renderer/browser_exposed_renderer_interfaces.cc": "binders->Add<mojom::ResourceUsageReporter>(base::BindRepeating(&CreateResourceUsageReporter,render_thread),base::SingleThreadTaskRunner::GetCurrentDefault());",
      "content/browser/renderer_host/render_frame_host_impl.cc": `
void RenderFrameHostImpl::BindMediaMetricsProviderReceiver(
    mojo::PendingReceiver<media::mojom::MediaMetricsProvider> receiver) {
  media::VideoDecodePerfHistory::SaveCallback save_stats_cb;
  if (GetSiteInstance()->GetBrowserContext()->GetVideoDecodePerfHistory()) {
    save_stats_cb = GetSiteInstance()->GetBrowserContext()->GetVideoDecodePerfHistory()->GetSaveCallback();
  }
  auto is_shutting_down_cb = base::BindRepeating(
      [](base::WeakPtr<RenderFrameHostImpl> rfh) {
        if (GetContentClient()->browser()->IsShuttingDown()) {
          return true;
        }
        return !rfh || rfh->GetLifecycleState() == LifecycleState::kPendingDeletion;
      },
      weak_ptr_factory_.GetWeakPtr());
  media::MediaMetricsProvider::Create(
      GetUserBrowserContext(*this)->IsOffTheRecord()
          ? media::MediaMetricsProvider::BrowsingMode::kIncognito
          : media::MediaMetricsProvider::BrowsingMode::kNormal,
      IsOutermostMainFrame()
          ? media::MediaMetricsProvider::FrameStatus::kTopFrame
          : media::MediaMetricsProvider::FrameStatus::kNotTopFrame,
      GetPage().last_main_document_source_id(), std::move(save_stats_cb),
      std::move(is_shutting_down_cb), CreateAutoPipReasonCallback(),
      std::move(receiver));
}
media::PictureInPictureEventsInfo::AutoPipReasonCallback
RenderFrameHostImpl::CreateAutoPipReasonCallback() {
  return base::BindRepeating(
      [](base::WeakPtr<RenderFrameHostImpl> rfh) {
        if (rfh == nullptr) {
          return media::PictureInPictureEventsInfo::AutoPipReason::kUnknown;
        }
        return rfh->delegate()->GetAutoPipInfo().auto_pip_reason;
      },
      weak_ptr_factory_.GetWeakPtr());
}`,
    };
    for (const [rel, body] of Object.entries(seed)) {
      const full = path.join(tmp, rel);
      fs.mkdirSync(path.dirname(full), { recursive: true });
      fs.writeFileSync(full, body);
    }
    assert.doesNotThrow(() => verifyChildProbeBinding(tmp));
    const rfhPath = path.join(tmp, "content/browser/renderer_host/render_frame_host_impl.cc");
    const origRfh = fs.readFileSync(rfhPath, "utf8");
    fs.writeFileSync(rfhPath, origRfh.replace("GetUserBrowserContext(*this)->IsOffTheRecord()", "false"));
    assert.throws(() => verifyChildProbeBinding(tmp), /BindZanMediaMetricsProvider/);
    fs.writeFileSync(rfhPath, origRfh.replace("GetAutoPipInfo().auto_pip_reason", "GetAutoPipInfo().reason"));
    assert.throws(() => verifyChildProbeBinding(tmp), /BindZanMediaMetricsProvider/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

function assertDrmWave4CContract(helperCc, sidebarCc, splitHeaderCc, toastCc) {
  // 1. LiveDrmTabHelpers uses WeakPtr rather than raw ZanDrmTabHelper*.
  assert.ok(
    helperCc.includes("std::vector<base::WeakPtr<ZanDrmTabHelper>>& LiveDrmTabHelpers()"),
    "LiveDrmTabHelpers must store base::WeakPtr<ZanDrmTabHelper>",
  );
  assert.ok(
    !helperCc.includes("std::vector<ZanDrmTabHelper*>& LiveDrmTabHelpers()"),
    "LiveDrmTabHelpers must not store raw ZanDrmTabHelper*",
  );
  // 1b. New on-demand allowlist pref is registered, read, and observed; OTR never writes auto-switch pref.
  assert.ok(helperCc.includes("registry->RegisterListPref(kDrmTabOnDemandAllowlistPref);"), "on_demand_allowlist pref must be registered");
  assert.ok(helperCc.includes("AppendCanonicalDomains(prefs, kDrmTabOnDemandAllowlistPref,"), "on_demand_allowlist pref must be read");
  const ctorBody = after(helperCc, "ZanDrmTabHelper::ZanDrmTabHelper(").split("ZanDrmTabHelper::~ZanDrmTabHelper()")[0];
  assert.ok(ctorBody.includes("kDrmTabOnDemandAllowlistPref") && ctorBody.includes("pref_registrar_.Add(pref, cb)"), "on_demand_allowlist pref must be observed");
  const clearAuto = after(helperCc, "void ZanDrmTabHelper::ClearDrmAutoSwitchOnEme()").split("\n}\n")[0];
  assert.ok(clearAuto.includes("WritableProfile(web_contents())"), "ClearDrmAutoSwitchOnEme must guard with WritableProfile");
  // 2. BuildDrmSnapshotDict projects canReenter and remembered.
  const buildDict = after(helperCc, "base::DictValue BuildDrmSnapshotDict(").split("\n}\n")[0];
  assert.ok(buildDict.includes('d.Set("canReenter", snap.can_reenter);'), "canReenter missing");
  assert.ok(buildDict.includes('d.Set("remembered", snap.remembered);'), "remembered missing");
  // 3. RefreshSnapshot edge-triggers fallback toast via ShouldEmitDrmFallbackToast and checks WeakPtr.
  const refresh = after(helperCc, "void ZanDrmTabHelper::RefreshSnapshot()").split("\n}\n")[0];
  assert.ok(refresh.includes("ShouldEmitDrmFallbackToast("), "RefreshSnapshot must use ShouldEmitDrmFallbackToast");
  assert.ok(refresh.includes("if (weak && should_toast && on_fallback_toast_)"), "RefreshSnapshot must guard fallback toast with WeakPtr");
  // 4. Sidebar wires drmForgetChoice, kDrmCard overlay intent, drmCard hide with WeakPtr re-check,
  //    split-aware drmRetry dismissal, and member-safe fullscreen-guarded nav-serial-bound HandleDrmFallbackToast.
  assert.ok(sidebarCc.includes('method == "drmForgetChoice"'), "sidebar missing drmForgetChoice");
  assert.ok(sidebarCc.includes("helper->OnUserForgetChoice();"), "sidebar must call OnUserForgetChoice");
  assert.ok(sidebarCc.includes('intent == kDrmCard ? "drmCard"'), "sidebar must route kDrmCard to drmCard intent");
  assert.ok(sidebarCc.includes('HideHostIntent("drmCard")'), "sidebar must hide drmCard on popup/tab cleanup");
  assert.ok(sidebarCc.includes("DismissDrmRetryToastIfNotVisible("), "sidebar must dismiss drmRetry toast when failed tab leaves visible set");
  assert.ok(sidebarCc.includes("DismissToastIfActionTabRemoved("), "sidebar must dismiss action toast when failed tab is removed");
  const closePopups = after(sidebarCc, "void ZanInvarSidebar::CloseTopToolbarPopups(").split("\n}\n")[0];
  assert.ok(closePopups.split('HideHostIntent("siteControls")')[1].includes("if (weak && shell_view_"), "CloseTopToolbarPopups must re-check weak before HideHostIntent(drmCard)");
  const onTabChange = after(sidebarCc, "void ZanInvarSidebar::OnTabStripModelChanged(").split("void ZanInvarSidebar::OnTabChangedAt(")[0];
  assert.ok(
    onTabChange.split('HideHostIntent("drmCard")')[1].includes("if (!weak_self) return;"),
    "OnTabStripModelChanged must return immediately if !weak_self after HideHostIntent(drmCard)",
  );
  const fbToast = after(sidebarCc, "void ZanInvarSidebar::HandleDrmFallbackToast(").split("\n}\n")[0];
  assert.ok(fbToast.includes("IsActiveHostWindow()"), "fallback toast must require active host window");
  assert.ok(fbToast.includes("IsFullscreen()"), "fallback toast must suppress in fullscreen");
  assert.ok(!fbToast.includes("active != browser_"), "fallback toast must support window-group member profiles");
  assert.ok(fbToast.includes("kZanToastDrmRetryAction"), "fallback toast must use kZanToastDrmRetryAction");
  assert.ok(fbToast.includes("FormatDrmFallbackToast("), "fallback toast must use FormatDrmFallbackToast");
  assert.ok(fbToast.includes("helper->GetWeakPtr()"), "fallback toast retry must capture WeakPtr");
  assert.ok(fbToast.includes("helper->CurrentRetryScopeKey()"), "fallback toast retry must capture CurrentRetryScopeKey");
  assert.ok(fbToast.includes("OnUserRetryFallbackToast("), "fallback toast retry must call OnUserRetryFallbackToast");
  // 5. Split header publishes drm snapshot, handles kDrmCard using SessionTabHelper::IdForTab (never tab handle),
  //    and routes forward via ResolveSplitHeaderForwardAction without falling back inside container.
  assert.ok(splitHeaderCc.includes('snap.Set("drm", BuildDrmSnapshotDict(drm->snapshot()));'), "split header must publish drm snapshot");
  const splitDrmCard = after(splitHeaderCc, "case SplitHeaderIntent::kDrmCard:").split("void ResetSampling()")[0];
  assert.ok(splitDrmCard.includes("SessionTabHelper::IdForTab(wc).id()"), "split header kDrmCard must pass SessionTabHelper tab id");
  assert.ok(!splitDrmCard.includes("GetHandle().raw_value()"), "split header kDrmCard must never pass TabInterface handle");
  assert.ok(!splitDrmCard.includes("ActivateTabAt("), "split header kDrmCard must not forcibly activate inactive split pane");
  const splitFwd = after(splitHeaderCc, "case SplitHeaderIntent::kForward:").split("case SplitHeaderIntent::kReload:")[0];
  assert.ok(splitFwd.includes("ResolveSplitHeaderForwardAction("), "split header forward must use ResolveSplitHeaderForwardAction");
  // 6. Toast widget uses ToastDurationMsForAction and split-safe drmRetry visibility dismissal.
  assert.ok(toastCc.includes("ToastDurationMsForAction(action_kind_)"), "ZanToastWidget::Show must use ToastDurationMsForAction");
  assert.ok(toastCc.includes("ShouldDismissDrmRetryToastWhenNotVisible("), "ZanToastWidget must use ShouldDismissDrmRetryToastWhenNotVisible");
  const dismissTab = after(toastCc, "void ZanToastWidget::DismissIfActionTab(").split("\n}\n")[0];
  assert.ok(dismissTab.includes("kZanToastDrmRetryAction"), "DismissIfActionTab must not dismiss active split drmRetry toast");
}

test("Wave 4C-1 wires DRM remember/forget, split-header card IDs, and fallback retry toasts", () => {
  const readFile = (rel) => fs.readFileSync(path.join(root, rel), "utf8");
  const helperCc = readFile("engine/overlay/chrome/browser/ui/zan/zan_drm_tab_helper.cc");
  const sidebarCc = readFile("engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc");
  const splitHeaderCc = readFile("engine/overlay/chrome/browser/ui/zan/zan_invar_split_header.cc");
  const toastCc = readFile("engine/overlay/chrome/browser/ui/zan/zan_toast_widget.cc");
  assertDrmWave4CContract(helperCc, sidebarCc, splitHeaderCc, toastCc);

  const baseline = [helperCc, sidebarCc, splitHeaderCc, toastCc];
  const cases = [
    [helperCc.replace("std::vector<base::WeakPtr<ZanDrmTabHelper>>& LiveDrmTabHelpers()", "std::vector<ZanDrmTabHelper*>& LiveDrmTabHelpers()"), sidebarCc, splitHeaderCc, toastCc],
    [helperCc.replace("registry->RegisterListPref(kDrmTabOnDemandAllowlistPref);", ""), sidebarCc, splitHeaderCc, toastCc],
    [helperCc.replace("kDrmTabOnDemandAllowlistPref,\n                               kDrmTabDenylistPref", "kDrmTabDenylistPref"), sidebarCc, splitHeaderCc, toastCc],
    [helperCc.replace("void ZanDrmTabHelper::ClearDrmAutoSwitchOnEme() {\n  Profile* profile = WritableProfile(web_contents());", "void ZanDrmTabHelper::ClearDrmAutoSwitchOnEme() {\n  Profile* profile = ProfileFor(web_contents());"), sidebarCc, splitHeaderCc, toastCc],
    [helperCc.replace('d.Set("canReenter", snap.can_reenter);', ""), sidebarCc, splitHeaderCc, toastCc],
    [helperCc.replace("if (weak && should_toast && on_fallback_toast_)", "if (should_toast && on_fallback_toast_)"), sidebarCc, splitHeaderCc, toastCc],
    [helperCc, sidebarCc.replace("helper->OnUserForgetChoice();", ""), splitHeaderCc, toastCc],
    [helperCc, sidebarCc.replaceAll('HideHostIntent("drmCard")', ""), splitHeaderCc, toastCc],
    [helperCc, sidebarCc.replace("DismissDrmRetryToastIfNotVisible(", "DismissToastIfActionTab("), splitHeaderCc, toastCc],
    [helperCc, sidebarCc.replace("if (!source_wc || !shell_view_ || !IsActiveHostWindow()) return;", "if (!source_wc || !shell_view_) return;"), splitHeaderCc, toastCc],
    [helperCc, sidebarCc.replace("if (!weak_self) return;\n      if (shell_view_)", "if (weak_self && shell_view_)"), splitHeaderCc, toastCc],
    [helperCc, sidebarCc.replace("helper->CurrentRetryScopeKey()", 'std::string("")'), splitHeaderCc, toastCc],
    [helperCc, sidebarCc.replace("OnUserRetryFallbackToast(", "OnUserRequestContainer("), splitHeaderCc, toastCc],
    [helperCc, sidebarCc.replace("kZanToastDrmRetryAction", '""'), splitHeaderCc, toastCc],
    [helperCc, sidebarCc, splitHeaderCc.replaceAll("SessionTabHelper::IdForTab(wc).id()", "tab->GetHandle().raw_value()"), toastCc],
    [helperCc, sidebarCc, splitHeaderCc.replace("case SplitHeaderIntent::kDrmCard: {", "case SplitHeaderIntent::kDrmCard: { model->ActivateTabAt(idx);"), toastCc],
    [helperCc, sidebarCc, splitHeaderCc.replace("ResolveSplitHeaderForwardAction(", "DrmTabCanGoForward("), toastCc],
    [helperCc, sidebarCc, splitHeaderCc, toastCc.replace("ToastDurationMsForAction(action_kind_)", "ToastDurationMs(!action_kind_.empty())")],
    [helperCc, sidebarCc, splitHeaderCc, toastCc.replace("ShouldDismissDrmRetryToastWhenNotVisible(", "false && (")],
  ];
  for (let i = 0; i < cases.length; i++) {
    assert.ok(cases[i].some((v, j) => v !== baseline[j]), `w4c case ${i} was a no-op`);
    assert.throws(() => assertDrmWave4CContract(...cases[i]), assert.AssertionError, `w4c case ${i} did not fail`);
  }
});
