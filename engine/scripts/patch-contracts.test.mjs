// Behavioral contract checks for Zan's Chromium patches, overlay seams, and real e2e judges.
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

function patchSides(rel) {
  const added = [], removed = [];
  for (const p of manifest.apply.patches) {
    for (const block of fs.readFileSync(path.join(root, p), "utf8").split(/^(?=diff --git )/m)) {
      if (!block.startsWith(`diff --git a/${rel} b/${rel}\n`)) continue;
      for (const hunk of block.split(/^@@ [^\n]*@@[^\n]*\n/m).slice(1)) {
        for (const line of hunk.split("\n")) {
          if (line[0] === "+") added.push(line.slice(1));
          else if (line[0] === "-") removed.push(line.slice(1));
        }
      }
    }
  }
  return { added: added.join("\n"), removed: removed.join("\n") };
}

const overlay = (name) => fs.readFileSync(path.join(root, "engine/overlay/chrome/browser/ui/zan", name), "utf8");
const squash = (text) => text.replace(/\s+/g, " ");
const after = (source, anchor) => {
  assert.ok(source.includes(anchor), anchor);
  return source.slice(source.indexOf(anchor));
};
const inOrder = (source, ...needles) => {
  let prev = -1;
  for (const needle of needles) {
    const idx = source.indexOf(needle);
    assert.ok(idx >= 0, `missing "${needle}"`);
    assert.ok(idx > prev, `"${needle}" out of order`);
    prev = idx;
  }
};
const inSeq = (source, ...needles) => {
  let pos = 0;
  for (const needle of needles) {
    const idx = source.indexOf(needle, pos);
    assert.ok(idx >= 0, `missing "${needle}" after offset ${pos}`);
    pos = idx + needle.length;
  }
};
const hasAll = (source, items) => {
  for (const item of items) assert.ok(source.includes(item), `missing ${item}`);
};
// Mutates element `idx` of `base` via `[idx, needle, repl]` (or `replaceAll` when `all: true`) and asserts `check` rejects it.
const assertMutationsFail = (check, base, edits) => {
  for (let i = 0; i < edits.length; i++) {
    const [idx, from, to, opts] = edits[i];
    const orig = base[idx];
    const next = opts?.all ? orig.replaceAll(from, to)
      : opts?.nth !== undefined ? (() => {
        let at = -1;
        for (let n = 0; n <= opts.nth; n++) {
          at = orig.indexOf(from, at + 1);
          assert.ok(at >= 0, `edit ${i}: missing occurrence ${opts.nth} of ${from}`);
        }
        return orig.slice(0, at) + to + orig.slice(at + from.length);
      })()
      : orig.replace(from, to);
    assert.notEqual(next, orig, `edit ${i} was a no-op`);
    const args = base.slice();
    args[idx] = next;
    assert.throws(() => check(...args), assert.AssertionError, `edit ${i} did not fail contract`);
  }
};

test("a Route D member never triggers Chromium's implicit first-window restore", () => {
  inSeq(postImage("chrome/browser/sessions/session_service.cc"),
    "ShouldTriggerSessionRestoreForBrowser(BrowserWindowInterface* browser)", "if (zan::IsMemberBrowser(browser))", "return false;");
});

test("the continue-session default and single-window profile startup", () => {
  inOrder(postImage("chrome/browser/prefs/session_startup_pref.cc"),
    "SessionStartupPref::GetDefaultStartupType()", "if (zan::IsShellEnabled())", "return SessionStartupPref::LAST;");
  assert.ok(postImage("chrome/browser/prefs/BUILD.gn").includes('"//chrome/browser/ui/zan:zan_switches"'));
  assert.match(postImage("chrome/browser/ui/startup/startup_browser_creator.cc"),
    /last_opened_profiles\.empty\(\) \|\| was_windows_notification_launch \|\|\s+zan::IsShellEnabled\(\)/);
});

test("Peek entry points: link context menu item, NavigateImpl, and Pinned auto-Peek throttle", () => {
  const menu = postImage("chrome/browser/renderer_context_menu/render_view_context_menu.cc");
  const navigator = postImage("chrome/browser/ui/navigator/browser_navigator.cc");
  const throttles = postImage("chrome/browser/chrome_content_browser_client_navigation_throttles.cc");
  assert.equal(menu.match(/kZanOpenLinkInPeekCommandId = (\d+);/)[1], overlay("zan_peek_policy.h").match(/kZanOpenLinkInPeekCommandId = (\d+);/)[1]);
  assert.match(menu, /u"Open link in Peek"[\s\S]*AppendProtocolHandlerSubMenu\(\)/);
  assert.match(menu, /id == zan::kZanOpenLinkInPeekCommandId\) \{\s+return navigation_allowed && IsOpenLinkAllowedByDlp\(params_\.link_url\)/);
  const exec = after(menu, "void RenderViewContextMenu::ExecuteCommand(");
  inOrder(exec, "zan::OpenLinkInPeek(", "RenderViewContextMenuBase::ExecuteCommand(");
  assert.match(exec, /CreateReferrer\(params_\.link_url, params_\),\s+params_\.frame_origin, gfx::Point\(params_\.x, params_\.y\)\);/);
  inOrder(after(menu, "void RenderViewContextMenu::RecordShownItem("), "kZanOpenLinkInPeekCommandId", "if (is_submenu)");
  inOrder(navigator, "zan::MaybeOpenLinkInPeek(*params)", "if (!params->source_contents && params->browser)");
  assert.match(throttles, /zan::MaybeAddPinnedAutoPeekNavigationThrottle\(registry\);\s+zan::MaybeAddDrmNavigationThrottle\(registry\);/);
  const wci = postImage("content/browser/web_contents/web_contents_impl.cc");
  inOrder(wci, "zan::SetCreatedWindowInfo(", "delegate_->AddNewContents(", "RemoveUserData(zan::CreatedWindowInfo::kUserDataKey)");
  const impl = overlay("zan_peek_entry_points.cc");
  inOrder(impl, "arm->Claim(nav,", "peek->Open(params.url,");
  inOrder(impl, "arm->ClaimPinnedAutoPeek(nav,", "peek->Open(params.url,");
  hasAll(impl, ["handle->WasInitiatedByLinkClick()", "handle->GetInitiatorFrameToken()"]);
  assert.doesNotMatch(impl, /WillRedirectRequest\s*\(|PostTask|DownloadUrlParameters/);
});

test("Peek leaves native downloads and renderer IPC unchanged", () => {
  const patch = fs.readFileSync(path.join(root, "engine/patches/0007-peek-entry-points.patch"), "utf8");
  assert.equal(patch.match(/^diff --git /gm).length, 3);
  for (const target of [
    "chrome/browser/download/chrome_download_manager_delegate.cc",
    "components/download/public/common/download_url_parameters.h",
    "content/browser/renderer_host/render_frame_host_impl.cc",
    "third_party/blink/public/mojom/frame/frame.mojom",
  ]) assert.ok(!manifest.upstreamPatches.includes(target), target);
});

test("the Views and Cocoa page menus wire the Invar seam on Windows and Google-only filter everywhere", () => {
  const views = postImage("chrome/browser/ui/views/renderer_context_menu/render_view_context_menu_views.cc");
  inSeq(views, "#if BUILDFLAG(IS_WIN)", "zan::CreateInvarContextMenuToolkitDelegate()", "std::make_unique<ToolkitDelegateViews>()");
  inSeq(views, "zan::MaybeRunInvarContextMenu(", "->RunMenuAt(parent, point, type);");
  inSeq(views, "zan::HideGoogleOnlyPageContextMenuItems(&menu_model_);", "toolkit_delegate()->RebuildMenu();", "// Don't show empty menus.");
  inSeq(views, "zan::GetInvarContextMenuBounds(toolkit_delegate())", "observer.OnContextMenuShown(params_, *zan_bounds);", "return;");
  const mac = postImage("chrome/browser/ui/cocoa/renderer_context_menu/render_view_context_menu_mac_cocoa.mm");
  inSeq(mac, "headless::IsHeadlessMode()", "zan::HideGoogleOnlyPageContextMenuItems(&menu_model_);", "MenuControllerCocoaDelegateImpl");
});

test("native toast routing: intercepts non-actionable toasts before currently_showing_toast_id_ and anchors fallback over web contents", () => {
  const toast = postImage("chrome/browser/ui/toasts/toast_controller.cc");
  inOrder(after(toast, "ShouldRenderToastOverWebContents()"), "zan::IsViewsToolbarHiddenForBrowser(browser_window_interface_.get())", "return true;", "BrowserWindowFullscreenController::From(");
  const show = after(toast, "const bool is_actionable =");
  assert.ok(squash(show).includes("!is_actionable && !current_toast_spec->is_actionable() && !current_toast_spec->has_throbber()"));
  inOrder(show, "can_route_to_zan && zan::IsShellEnabled()", "zan::MaybeShowZanToastForBrowser(", "params.toast_close_callback.RunAndReset();", "return;", "currently_showing_toast_id_ = params.toast_id;");
});

for (const page of ["settings", "extensions", "history", "downloads"]) {
  test(`chrome://${page} reload waits for its entry module before painting`, () => {
    const html = postImage(`chrome/browser/resources/${page}/${page}.html`);
    const modules = (html.match(/<script\b[^>]*>/g) ?? []).filter((tag) => tag.includes(`src="${page}.js"`));
    assert.equal(modules.length, 1);
    assert.match(modules[0], /\stype="module"/);
    assert.match(modules[0], /\sblocking="render"/);
    assert.doesNotMatch(modules[0], /\sasync\b/);
    inOrder(html, modules[0], "</head>", "<body");
  });
}

test("Zan shuts off AIM and rejects suppressed WebUI before creation or display", () => {
  const ui = "chrome/browser/ui/";
  const views = ui + "views/omnibox/";
  const base = postImage(views + "omnibox_popup_presenter_base.cc");
  const aim = postImage(views + "omnibox_popup_aim_presenter.cc");
  const bar = postImage(ui + "views/location_bar/location_bar_view.cc");
  assert.match(postImage(views + "omnibox_popup_view_views.cc"), /!zan::IsViewsToolbarHiddenForBrowser\(location_bar_view_->GetBrowser\(\)\)/);
  assert.match(postImage(ui + "omnibox/omnibox_next_features.cc"), /IsAimPopupFeatureEnabled\(\) \{\s+return !zan::IsShellEnabled\(\) &&/);
  assert.match(bar, /CreateOmniboxPopupAimPresenterIfEligible\(\) \{\s+if \(zan::IsShellEnabled\(\)\) \{\s+return false;/);
  assert.match(aim, /::CreateWebUIContent\([^)]*\) \{\s+if \(ShouldSuppressZanPopup\(\)\) \{\s+return nullptr;/);
  assert.match(base, /::AdoptWebUIContents\([^)]*\) \{\s+if \(ShouldSuppressZanPopup\(\)\) \{\s+return nullptr;/);
  for (const src of [base, aim, postImage(views + "omnibox_popup_full_presenter.cc")]) {
    assert.match(src, /::Show\(\) \{\s+if \(ShouldSuppressZanPopup\(\)\) \{\s+return;/);
  }
  assert.match(base, /::GetOrCreateWebUIContent\(CreationReason reason\) \{\s+if \(ShouldSuppressZanPopup\(\)\) \{\s+return nullptr;/);
  inOrder(after(base, "OmniboxPopupPresenterBase::ShowWidget("), "if (ShouldSuppressZanPopup())", "Hide();", "SetPopupState(OmniboxPopupState::kNone)", "is_open_ = true;");
  const closing = after(bar, "switch (old_state)");
  for (const close of ["omnibox_popup_view_->UpdatePopupAppearance();", "popup_host()->Hide();", "omnibox_popup_aim_presenter_->Hide();"]) {
    inOrder(closing, close, "RejectPopupState(new_state);", "switch (new_state)");
  }
  assert.match(postImage(views + "omnibox_popup_view_webui.cc"), /popup_host_->Show\(\);\s+if \(!popup_host_->GetWebUIContent\(\)\) \{\s+return;/);
  for (const method of ["FocusLocation", "FocusSearch", "ShowContextMenu", "OpenContextMenu"]) {
    assert.match(bar.split("LocationBarView::" + method + "(")[1], /^[^{]*\{\s+if \(zan::IsViewsToolbarHiddenForBrowser\(browser_\)\)/);
  }
});

test("Cmd/Ctrl+K and Ctrl+E are not hijacked and focused page gets tab undo/redo first", () => {
  const cmdPatch = fs.readFileSync(path.join(root, "engine/patches/0003-commands.patch"), "utf8");
  assert.doesNotMatch(cmdPatch, /kVK_ANSI_K|ZAN_MAC_CMD_K_SHORTCUT/);
  const view = postImage("chrome/browser/ui/views/frame/browser_view.cc");
  const pre = view.split("ZAN_WAVE5_PREHANDLE_KBD")[1].split("browser_widget_->PreHandleKeyboardEvent")[0];
  assert.doesNotMatch(pre, /ui::VKEY_K|ui::VKEY_E|IDC_FOCUS_SEARCH/);
  assert.match(pre, /ui::VKEY_C[\s\S]*?zan_cmd = IDC_COPY_URL;/);
  assert.match(pre, /!keyboard_locked && !IsRunningInForcedAppMode\(\)/);
  assert.match(view.split("ZAN_TAB_UNDO_PAGE_FIRST")[1], /IsTabUndoOrRedoAccelerator\([\s\S]*?!focus_manager->HasPriorityHandler\(accelerator\)\) \{\s+return content::KeyboardEventProcessingResult::NOT_HANDLED;/);
  inOrder(view, "ZAN_TAB_UNDO_PAGE_FIRST", "browser_widget_->PreHandleKeyboardEvent(event)");
});

test("Little Zan routes external launches, transfers pages, and owns permissions + Windows caption controls", () => {
  const mac = postImage("chrome/browser/app_controller_mac.mm");
  inOrder(mac, "MaybeForceOffTheRecordMode", "if (zan::RouteLittleZanExternalLinks(", "FindTabbedBrowser");
  const win = postImage("chrome/browser/ui/startup/startup_browser_creator_impl.cc");
  inOrder(win, "LaunchResult::kNormally : LaunchResult::kWithGivenUrls", "RouteLittleZanExternalLinks(profile_, tabs,", "tabs = provider.GetPreferencesTabs(");
  assert.match(win, /kWithGivenUrls && tabs\.empty\(\)\) \{\s+return;/);
  const prefs = postImage("chrome/browser/ui/tabs/tab_strip_prefs.cc");
  hasAll(prefs, ['RegisterBooleanPref("zan.little_zan_external_links", false)', 'RegisterStringPref("zan.library_section", "downloads")']);

  const menu = postImage("chrome/browser/renderer_context_menu/render_view_context_menu.cc");
  assert.equal(menu.match(/kLittleZanCommandId = (\d+);/)[1], overlay("zan_little_zan_policy.h").match(/kLittleZanCommandId = (\d+);/)[1]);
  inOrder(menu, 'u"Open with Little Zan"', 'u"Open link in Peek"');
  inOrder(after(menu, "void RenderViewContextMenu::ExecuteCommand"), "zan::OpenLittleZan(", "RenderViewContextMenuBase::ExecuteCommand(");

  const rawHost = overlay("zan_little_zan.cc");
  const host = squash(rawHost);
  inOrder(after(rawHost, "bool Promote("), "PrepareLittleZanTarget", "page_->SetWebContents(nullptr)", "contents_->SetDelegate(nullptr)", "AppendWebContents(std::move(contents_)", "GetWindow()->Activate()");
  assert.doesNotMatch(rawHost, /DWMWA_CAPTION_BUTTON_BOUNDS|DwmGetWindowAttribute|<dwmapi\.h>|kForceNative|ZAN_INVAR_EMBED_NON_ACTIVATING/);
  assert.ok(overlay("zan_little_zan_policy.h").includes("kLittleZanDwmTopInset = 1;"));
  hasAll(host, ['snap.Set("winCaptionButtons", !!BUILDFLAG(IS_WIN))', "SetHasWindowSizeControls(true)", "standalone_host_.Attach(", "standalone_host_.DetachForPromoteOrDestroy(", "void RequestMediaAccessPermission(", "MediaCaptureDevicesDispatcher::GetInstance()->ProcessMediaAccessRequest(", "bool CheckMediaAccessPermission(", "permissions->UpdateAnchor()", "install_static::GetBaseAppId()", "ui::win::ClearWindowPropertyStore("]);
  assert.ok(!host.includes("host->GetHWND()"));

  const standalone = squash(overlay("zan_standalone_web_contents_host.cc"));
  inOrder(standalone, "ExternalProtocolObserver", "WebContentsModalDialogManager::CreateForWebContents(", "PageSpecificContentSettings::CreateForWebContents(", "permissions::PermissionRequestManager::CreateForWebContents(");
  hasAll(standalone, ["ShouldResetStandalonePermissionRequestManagerOnDetach(", "ResolveStandalonePermissionManagerOwnershipOnAttach(", "prm->has_pending_requests()", "void ZanStandaloneWebContentsHost::WebContentsDestroyed()", "ShouldAutoCloseStandaloneOnDownload(", "download::DOWNLOAD_INTERRUPT_REASON_FILE_BLOCKED", "download::DownloadItem::InsecureDownloadStatus::SILENT_BLOCK"]);
  assert.ok(!standalone.includes("source->GetPrimaryMainFrame()->GetLastCommittedOrigin()"));
  inOrder(after(standalone, "void ZanStandaloneWebContentsHost::CloseIfStillEmptyForDownload("), "!download_auto_close_armed_", "expected_generation != main_frame_nav_generation_", "web_contents_->GetController().IsInitialNavigation()", "web_contents_->Close();");

  const peek = squash(overlay("zan_peek_widget.cc"));
  hasAll(peek, ["ZanStandaloneWebContentsHost", "standalone_host_->DetachForPromoteOrDestroy(", "void ZanPeekWidget::CloseContents(content::WebContents* source) { if (source == contents_.get()) { Close(); } }"]);
});

test("sidebar overlay declares its Chromium header dependencies", () => {
  const h = overlay("zan_invar_sidebar.h");
  hasAll(h, ['#include "base/memory/raw_ptr_exclusion.h"', '#include "chrome/browser/ui/zan/zan_hooks.h"']);
  assert.match(h, /namespace views \{[^}]*class View;/);
});

test("sidebar drag target remains an opaque registry key", () => {
  assert.match(overlay("zan_invar_sidebar.h"), /RAW_PTR_EXCLUSION const BrowserWindowInterface\* drop_target_browser\s*=\s*nullptr;/);
  assert.doesNotMatch(overlay("zan_invar_sidebar.cc"), /drop_target_browser\s*->/);
});

test("the M160 layout hook synchronizes normal window geometry", () => {
  const view = postImage("chrome/browser/ui/views/frame/multi_contents_view.cc");
  inOrder(after(view, "void MultiContentsView::BeforeApplyLayout("), "SyncZanInsetFrameVisuals(", "if (!target_content_bounds_)");
  assert.match(view, /ShouldUseInsetCornerMask\(zan::IsShellEnabled\(\), is_normal,\s*is_fullscreen, is_in_split,/);
});

test("the popup creation guard precedes the prewarm pool and its fast paths", () => {
  const create = after(postImage("chrome/browser/ui/views/omnibox/omnibox_popup_presenter_base.cc"),
    "OmniboxPopupPresenterBase::GetOrCreateWebUIContent(CreationReason reason)");
  inOrder(create, "if (ShouldSuppressZanPopup())", "return nullptr;", "if (auto* content = GetWebUIContent())");
  inOrder(create, "return nullptr;", "if (IsPrewarm(reason))");
});

test("Windows shell dialogs never treat a WS_CHILD member window as their owner", () => {
  const base = postImage("ui/shell_dialogs/base_shell_dialog_win.cc");
  inOrder(base.split("BaseShellDialogImpl::BeginRun(")[1].split("void BaseShellDialogImpl::EndRun")[0],
    "owner = ResolveRootOwner(owner);", "CHECK(!owner || owner == GetAncestor(owner, GA_ROOT),");
  inOrder(base.split("bool BaseShellDialogImpl::IsRunningDialogForOwner(HWND owner) const {")[1],
    "owner = ResolveRootOwner(owner);", "GetOwners().find(owner)");
  assert.ok(base.includes("SetOwnerEnabled(ResolveRootOwner(owner), false);"));
  const select = postImage("ui/shell_dialogs/select_file_dialog_win.cc");
  inOrder(select, "BeginRun(owner);", "HWND dialog_owner = run_state->owner;", "default_extension, dialog_owner,", "std::move(run_state)");
  assert.doesNotMatch(select, /default_extension, owner,/);
});

const placeholderInsertFlags = (source) => {
  assert.equal(source.split("zan::MarkAsEmptyPlaceholderTab(wc.get());").length - 1, 2);
  return ["void TabStripModel::ExecuteCloseTabs(", "if (!reentrancy_guard_ && !closing_all_) {"].map((anchor) => {
    const body = after(source, anchor);
    const mark = body.indexOf("zan::MarkAsEmptyPlaceholderTab(wc.get());");
    assert.ok(mark >= 0, anchor);
    const append = body.slice(mark).match(/^[^\n]*\n\s*zan_placeholder = wc\.get\(\);\n\s*AppendWebContents\(std::move\(wc\), \/\*foreground=\*\/(true|false)\);/);
    assert.ok(append, anchor);
    return append[1];
  });
};

test("the last-tab close placeholder is appended in the background", () => {
  const source = postImage("chrome/browser/ui/tabs/tab_strip_model.cc");
  assert.deepEqual(placeholderInsertFlags(source), ["false", "false"]);
  assert.deepEqual(placeholderInsertFlags(source.replaceAll("/*foreground=*/false", "/*foreground=*/true")), ["true", "true"]);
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
  assert.match(delegate, /bool DowngradeManagerDelegateImpl::UserDataSnapshotEnabled\(\) const \{\n\s+\/\/[^\n]*\n\s+return false;\n\}/);
  assert.doesNotMatch(delegate, /IsEnterpriseDevice|RetrieveDMToken/);
});

const assertVizReentrancyContract = (viz, vizHeader, texView) => {
  assert.match(vizHeader, /gpu::ContextResult TryCreateContextsForGpuCompositing\(\s*scoped_refptr<gpu::GpuChannelHost>& gpu_channel_host\);/);
  const shared = viz.split("if (!main_context_provider_) {")[1]?.split("if (gpu_compositing) {")[0] ?? "";
  inOrder(shared, "gpu_channel_establish_factory_->EstablishGpuChannelSync();", "if (is_gpu_compositing_disabled_) {\n        return nullptr;", "TryCreateContextsForGpuCompositing(gpu_channel_host);");
  assert.match(shared, /if \(gpu::IsFatalOrSurfaceFailure\(context_result\) &&\s+!is_gpu_compositing_disabled_\) \{\s+DisableGpuCompositing\(nullptr\);/);
  const onEstablished = viz.split("if (gpu_compositing) {")[1]?.split("VizProcessTransportFactory::TryCreateContextsForGpuCompositing(")[0] ?? "";
  inOrder(onEstablished, "TryCreateContextsForGpuCompositing(gpu_channel_host);", "if (!compositor_weak_ptr) {\n      return;");
  assert.match(onEstablished, /if \(!is_gpu_compositing_disabled_\) \{\s+DisableGpuCompositing\(compositor\);\s+\}\s+gpu_compositing = false;/);
  const tryCreate = after(viz, "VizProcessTransportFactory::TryCreateContextsForGpuCompositing(");
  assert.match(tryCreate, /^VizProcessTransportFactory::TryCreateContextsForGpuCompositing\(\s*scoped_refptr<gpu::GpuChannelHost>& gpu_channel_host\)\s*\{/);
  inOrder(after(tryCreate, 'UMA_HISTOGRAM_BOOLEAN("GPU.EstablishGpuChannelSyncRetry",'), "if (is_gpu_compositing_disabled_) {\n      return gpu::ContextResult::kFatalFailure;", "if (!gpu_channel_host) {");
  assert.doesNotMatch(tryCreate, /CreateContextProvider\(\s*std::move\(gpu_channel_host\)/);
  const bind = after(texView, "void ZanInvarTextureViewWin::BindContextProvider() {").split("\n}\n")[0];
  inOrder(bind, "if (context_provider_) return;", "if (gpu && !gpu->HardwareAccelerationEnabled()) return;", "SharedMainThreadRasterContextProvider()");
};

test("VizProcessTransportFactory guards software-compositing re-entrancy after EstablishGpuChannelSync", () => {
  assertVizReentrancyContract(
    postImage("content/browser/compositor/viz_process_transport_factory.cc"),
    postImage("content/browser/compositor/viz_process_transport_factory.h"),
    overlay("zan_invar_texture_view_win.cc"),
  );
});

test("removing VizProcessTransportFactory re-entrancy or BindContextProvider hardware-accel guards fails the contract", () => {
  const base = [
    postImage("content/browser/compositor/viz_process_transport_factory.cc"),
    postImage("content/browser/compositor/viz_process_transport_factory.h"),
    overlay("zan_invar_texture_view_win.cc"),
  ];
  assertMutationsFail(assertVizReentrancyContract, base, [
    [0, "if (is_gpu_compositing_disabled_) {\n        return nullptr;\n      }", ""],
    [0, "if (!compositor_weak_ptr) {\n      return;\n    }", ""],
    [0, "main_context_provider_ = CreateContextProvider(\n        gpu_channel_host,", "main_context_provider_ = CreateContextProvider(\n        std::move(gpu_channel_host),"],
    [1, "scoped_refptr<gpu::GpuChannelHost>& gpu_channel_host);", "scoped_refptr<gpu::GpuChannelHost> gpu_channel_host);"],
    [2, "if (gpu && !gpu->HardwareAccelerationEnabled()) return;", ""],
  ]);
});

const assertSentryCrashpadContract = (macClient, macPolicyClient, winClient, contentClient, crashKeys, browserPrefs, posixMetrics, winMetrics, sidebar) => {
  for (const client of [macClient, winClient]) {
    hasAll(client, [
      "zan::IsCrashUploadDisabledForCurrentProcess(",
      "if (GetUploadUrl().empty() || IsRunningUnattended()) {\n    return false;\n  }",
      "return zan::ResolveCrashUploadUrl();",
      "return zan::BuildExtraCrashAnnotations(",
    ]);
  }
  assert.ok(macClient.includes("zan::HasCrashOptOutSentinel(crash_dir.value())"));
  assert.ok(winClient.includes("zan::HasCrashOptOutSentinelW(crash_dir)"));
  hasAll(macPolicyClient, ["ZAN_CRASH_POLICY_ONLY_FORCE_DISABLE", "!metrics_reporting_enabled"]);
  hasAll(winClient, ["ZAN_CRASH_POLICY_ONLY_FORCE_DISABLE", "!enforced_enabled"]);
  assert.ok(posixMetrics.includes("ZAN_CRASH_NO_UMA_CLOBBER") && !posixMetrics.includes("crash_reporter::SetUploadConsent(consented);"));
  assert.ok(winMetrics.includes("ZAN_CRASH_NO_UMA_CLOBBER") && !winMetrics.includes("SetUploadConsent_ExportThunk(may_record_and_upload)"));
  const activeUrl = after(contentClient, "void ChromeContentClient::SetActiveURL(").split("\n}\n")[0];
  assert.doesNotMatch(activeUrl, /url-chunk|top-origin/);
  assert.match(activeUrl, /\breturn;/);
  inOrder(after(crashKeys, "bool IsBoringSwitch(const std::string& flag) {"),
    "if (zan::IsSensitiveCrashFlag(flag)) {\n    return true;\n  }", "if (crash_keys::IsDefaultBoringSwitch(flag))");
  hasAll(crashKeys, ["ZAN_CRASH_PII_STRIP_FEATURE_PARAMS", "zan::StripFeatureParams("]);
  assert.ok(!crashKeys.includes("SetFeaturesFromCommandLine(command_line);"));
  assert.ok(browserPrefs.includes('registry->RegisterBooleanPref("zan.crash_reporting_enabled", true);'));
  hasAll(sidebar, [
    'snap.Set("crashReportingEnabled",',
    "kCrashReportingEnabledPref",
    "crash_reporter::GetCrashpadDatabasePath()",
    '"sentinel_sync_failed"',
    "const bool effective_upload =\n      enabled && !IsCrashUploadDisabledInBrowserProcess() &&\n      !zan::ResolveCrashUploadUrl().empty();",
    "crash_reporter::SetUploadConsent(effective_upload);",
    "SetUploadConsent_ExportThunk(effective_upload);",
  ]);
};

const sentryCrashpadBase = () => [
  postImage("chrome/app/chrome_crash_reporter_client.cc"),
  postImage("chrome/app/chrome_crash_reporter_client_mac.mm"),
  postImage("chrome/app/chrome_crash_reporter_client_win.cc"),
  postImage("chrome/common/chrome_content_client.cc"),
  postImage("chrome/common/crash_keys.cc"),
  postImage("chrome/browser/prefs/browser_prefs.cc"),
  postImage("chrome/installer/util/google_update_settings_posix.cc"),
  postImage("chrome/browser/metrics/chrome_metrics_services_manager_client.cc"),
  overlay("zan_invar_sidebar.cc"),
];

test("Sentry Crashpad patches enforce URL resolution, opt-out consent, PII scrubbing, and Local State sync", () => {
  assertSentryCrashpadContract(...sentryCrashpadBase());
});

test("removing Crashpad PII scrubbing, unattended guard, or opt-out sentinel fails the contract", () => {
  assertMutationsFail(assertSentryCrashpadContract, sentryCrashpadBase(), [
    [0, "zan::HasCrashOptOutSentinel(crash_dir.value())", "false"],
    [1, "!metrics_reporting_enabled", "true"],
    [2, "if (GetUploadUrl().empty() || IsRunningUnattended()) {\n    return false;\n  }", ""],
    [3, "return;", 'active_url.Set("url-chunk");'],
    [4, "if (zan::IsSensitiveCrashFlag(flag)) {\n    return true;\n  }", ""],
    [4, "SetFeaturesFromCommandLine(sanitized_features);", "SetFeaturesFromCommandLine(command_line);"],
    [5, "true);", "false);"],
    [6, "ZAN_CRASH_NO_UMA_CLOBBER", "ZAN_CRASH_NO_UMA_CLOBBER\ncrash_reporter::SetUploadConsent(consented);"],
    [8, "effective_upload", "enabled"],
  ]);
});

test("macOS tryToTerminateApplication early cancel and browser_shutdown update-preserve lifecycle", () => {
  const appController = postImage("chrome/browser/app_controller_mac.mm");
  const browserShutdown = postImage("chrome/browser/lifetime/browser_shutdown.cc");
  inSeq(appController, "void CancelZanUpdateRestartPreserve()", "zan::CancelUpdateRestartPreserve();", "local_state->ClearPref(zan::kPreserveSessionNextRestorePref);");
  inSeq(appController, "- (void)tryToTerminateApplication {", "ConfirmQuitResultAborted", "CancelZanUpdateRestartPreserve();", "return;",
    "shouldQuitWithInProgressDownloads", "CancelZanUpdateRestartPreserve();", "return;",
    "DownloadCoreService::CancelAllDownloads(", "CancelZanUpdateRestartPreserve();", "return;",
    "- (void)stopTryingToTerminateApplication {", "CancelZanUpdateRestartPreserve();");
  inSeq(browserShutdown, "ConsumeUpdateRestartPreserveArmed()", "kPreserveSessionNextRestorePref, true);", "CommitPendingWrite();",
    "zan::CancelUpdateRestartPreserve();", "pref_service->ClearPref(zan::kPreserveSessionNextRestorePref);");
});

test("a wandered pin of a restored session comes back at its page", () => {
  const restore = postImage("chrome/browser/ui/browser_tabrestore.cc");
  inOrder(restore, "zan::RestoreTabPlacement(web_contents.get(), extra_data);", "zan::RestoreAtPin(web_contents.get(), entries,");
  assert.ok(restore.includes("  if (from_session_restore) {  // ZAN_RESTORE_AT_PIN\n"));
});

const assertPromotionalStartupInfobarsSuppressed = (infobarUtils) => {
  hasAll(infobarUtils, [
    "if (!zan::IsShellEnabled() && !google_apis::HasAPIKeyConfigured()) {  // ZAN_SUPPRESS_API_KEYS_INFOBAR",
    "  // ZAN_SUPPRESS_STARTUP_LAUNCH_INFOBAR\n  if (!zan::IsShellEnabled()) {",
    "  // ZAN_SUPPRESS_PROMOTIONAL_STARTUP_INFOBARS\n  if (zan::IsShellEnabled() || is_web_app ||",
  ]);
};

test("Zan suppresses Chromium promotional startup infobars even without --no-first-run", () => {
  assertPromotionalStartupInfobarsSuppressed(postImage("chrome/browser/ui/startup/infobar_utils.cc"));
});

test("removing startup infobar suppression guards fails the contract", () => {
  assertMutationsFail(assertPromotionalStartupInfobarsSuppressed, [postImage("chrome/browser/ui/startup/infobar_utils.cc")], [
    [0, "if (!zan::IsShellEnabled()) {", "if (true) {"],
    [0, "if (zan::IsShellEnabled() || is_web_app ||", "if (is_web_app ||"],
    [0, "!zan::IsShellEnabled() && !google_apis::HasAPIKeyConfigured()", "!google_apis::HasAPIKeyConfigured()"],
  ]);
});

test("a native tab the sidebar has hidden never opens its hover card", () => {
  assert.ok(squash(postImage("chrome/browser/ui/views/tabs/hovercard/tab_hover_card_controller.cc")).includes(
    "if (anchor_target && (!anchor_target->IsValidHoverCardTarget() || !anchor_target->GetView()->IsDrawn())) { anchor_target = nullptr; }",
  ));
});

function assertDownloadBubbleNeverByItself(source) {
  assert.match(source, /OnNewItem\(may_show_animation &&\s+!zan::AnnouncesDownloads\(browser_\) &&/);
  assert.equal(source.match(/bool may_show_details =\s+!zan::AnnouncesDownloads\(browser_\) && model\.ShouldShowInBubble\(\) &&/g)?.length, 2);
  assert.equal(source.match(/may_show_details =/g).length, 2);
}

test("Chromium's download bubble never opens by itself where Zan lists the downloads", () => {
  assertDownloadBubbleNeverByItself(postImage("chrome/browser/download/bubble/download_bubble_ui_controller.cc"));
});

test("a download bubble that opens by itself fails the contract", () => {
  const source = postImage("chrome/browser/download/bubble/download_bubble_ui_controller.cc");
  assertMutationsFail(assertDownloadBubbleNeverByItself, [source], [
    [0, "!zan::AnnouncesDownloads(browser_) && model.", "model."],
    [0, "!zan::AnnouncesDownloads(browser_) &&\n", "true &&\n"],
  ]);
  assert.throws(() => assertDownloadBubbleNeverByItself(source + "\n  if (is_done) may_show_details = true;\n"), assert.AssertionError);
});

test("a build that is not Chrome never starts the stack sampling profiler", () => {
  const check = (source) => assert.match(squash(source), /if \(command_line->HasSwitch\(switches::kDisableStackProfiler\)\) return \{std::nullopt, std::nullopt\}; #if BUILDFLAG\(CHROME_FOR_TESTING\) \|\| !BUILDFLAG\(GOOGLE_CHROME_BRANDING\) [^#{}]*if \(!::IsBrowserTestModeEnabled\(\)\) \{ return \{std::nullopt, std::nullopt\}; \} #endif const std::optional<version_info::Channel> release_channel =/);
  const source = postImage("chrome/common/profiler/thread_profiler_configuration.cc");
  check(source);
  assertMutationsFail(check, [source], [
    [0, " || !BUILDFLAG(GOOGLE_CHROME_BRANDING)", ""],
    [0, "if (!::IsBrowserTestModeEnabled()) {\n    return {std::nullopt, std::nullopt};\n  }\n#endif", "#endif"],
  ]);
});

const profilerLook = (rootArgs, ...owned) => ({ root: rootArgs === null ? null : { pid: 1, ppid: 0, args: rootArgs }, owned: owned.map((args, i) => ({ pid: 10 + i, ppid: 1, args })) });
const profilerDb = "/p/Crashpad";
const profilerKinds = (gpu = "") => ["helper --type=gpu-process" + gpu, "helper --type=utility --utility-sub-type=network.mojom.NetworkService",
  "helper --type=renderer", `chrome_crashpad_handler --database=${profilerDb}`];

test("the stack profiler judge keeps what it saw once and needs its evidence at the last look", () => {
  const browser = "Chromium --user-data-dir=/p";
  const clean = judgeStackProfiler([profilerLook(browser, ...profilerKinds())], { database: profilerDb, platform: "darwin" });
  assert.deepEqual([clean.exit, clean.failed, clean.unjudged], [0, [], []]);
  const died = judgeStackProfiler([profilerLook(browser, ...profilerKinds(" --start-stack-profiler")), profilerLook(null, profilerKinds()[3])],
    { database: profilerDb, platform: "darwin" });
  assert.equal(died.exit, 1);
  assert.match(died.failed[0], /1 processes carried --start-stack-profiler: gpu-process/);
  for (const last of [profilerLook(null, profilerKinds()[3]), profilerLook(browser, ...profilerKinds().slice(1)), profilerLook("", ...profilerKinds()),
    profilerLook(browser, ...profilerKinds().slice(0, 3), "chrome_crashpad_handler --database=/elsewhere/Crashpad")]) {
    const r = judgeStackProfiler([profilerLook(browser, ...profilerKinds()), last], { database: profilerDb, platform: "darwin" });
    assert.equal(r.exit, 2, JSON.stringify(r));
    assert.deepEqual(r.passed, []);
  }
  assert.equal(judgeStackProfiler([profilerLook(browser, ...profilerKinds("  --start-stack-profiler"))], { database: profilerDb, expectSampling: true, platform: "darwin" }).exit, 0);
  assert.equal(judgeStackProfiler([profilerLook(browser, ...profilerKinds())], { database: profilerDb, expectSampling: true, platform: "darwin" }).exit, 1);
});

test("the stack profiler judge refuses a browser whose command line decides sampling, in every spelling", () => {
  for (const [args, platform] of [["Chromium --disable-stack-profiler", "darwin"], ["Chromium -disable-stack-profiler --x", "darwin"],
    ["chrome.exe /Disable-Stack-Profiler", "win32"], ["chrome.exe -DISABLE-STACK-PROFILER", "win32"], ['"chrome.exe" "--disable-stack-profiler"', "win32"],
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
  assert.match(squash(source.replace(/^\s*\/\/[^\n]*\n/gm, "")),
    /void RootCompositorFrameSinkImpl::Resize\(const gfx::Size& size\) \{ if \(!display_->resize_based_on_root_surface\(\)\) display_->Resize\(size\); #if BUILDFLAG\(IS_APPLE\) next_forced_ca_layer_params_update_time_ = base::TimeTicks\(\); #endif \}/);
}

test("a display resize lets the next frame's CALayerParams through to the browser", () => {
  assertResizeDisarmsCALayerParamsDedupe(postImage("components/viz/service/frame_sinks/root_compositor_frame_sink_impl.cc"));
});

test("a resize that leaves the CALayerParams dedupe armed fails the contract", () => {
  assertMutationsFail(assertResizeDisarmsCALayerParamsDedupe, [postImage("components/viz/service/frame_sinks/root_compositor_frame_sink_impl.cc")], [
    [0, "  next_forced_ca_layer_params_update_time_ = base::TimeTicks();\n", ""],
    [0, "= base::TimeTicks();", "= base::TimeTicks::Now() + base::Seconds(10);"],
    [0, "#if BUILDFLAG(IS_APPLE)", "#if !BUILDFLAG(IS_APPLE)"],
  ]);
});

test("setting AXEnhancedUserInterface on Zan turns on the native APIs, never the screen reader mode", () => {
  const app = postImage("chrome/browser/chrome_browser_application_mac.mm");
  const sides = patchSides("chrome/browser/chrome_browser_application_mac.mm");
  const shim = postImage("chrome/app_shim/app_shim_application.mm");
  const shimSides = patchSides("chrome/app_shim/app_shim_application.mm");
  const host = postImage("chrome/browser/apps/app_shim/app_shim_host_mac.cc");
  const hostSides = patchSides("chrome/browser/apps/app_shim/app_shim_host_mac.cc");
  const container = postImage("content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm");
  const delegate = postImage("chrome/app/chrome_main_delegate.cc");

  for (const [src, what] of [[app, "browser"], [shim, "app shim"]]) {
    assert.match(src, /isEqualToString:@"AXEnhancedUserInterface"[\s\S]*?\[self enableAccessibilityForAssistiveTechnology\];/, what);
    assert.match(src, /\[self enableAccessibilityForAssistiveTechnology\];\s+return \[super accessibilityRole\];/, what);
  }
  assert.ok(squash(app).includes("_sonomaAccessibilityRefinementsAreActive ? ui::AXMode(ui::AXMode::kNativeAPIs) : ui::kAXModeBasic"));
  assert.ok(squash(app).includes("if (!_scoped_accessibility_mode_system && [self systemAssistiveTechnologyIsOn])"));
  assert.ok(squash(app).includes("NSWorkspace.sharedWorkspace.switchControlEnabled") && squash(app).includes('CFSTR("CommandAndControlEnabled")'));
  assert.doesNotMatch(sides.added, /enableScreenReaderCompleteMode|kScreenReader|performSelector|_scoped_accessibility_mode_voiceover/);
  assert.equal(sides.added.split("kAXModeComplete").length, 2);
  assert.doesNotMatch(sides.removed, /voiceOverStateChanged|_scoped_accessibility_mode_voiceover\b(?! *\))/);
  assert.ok(sides.removed.includes("[self enableScreenReaderCompleteModeAfterDelay:[value boolValue]];"));
  assert.doesNotMatch(shimSides.added, /performSelector|AfterDelay/);
  assert.ok(squash(shim).includes("AppShimScreenReaderSupportMode::kPartial"));
  assert.ok(squash(shim).includes("(walking.boolValue && !_assistiveTechnologySeen)"));
  assert.match(squash(host), /AppShimScreenReaderSupportMode::kComplete:[\s\S]*ui::kAXModeBasic \| ui::AXMode::kFromPlatform[\s\S]*AppShimScreenReaderSupportMode::kPartial:[\s\S]*EnableAccessibilityForAssistiveTechnology\(\);/);
  assert.doesNotMatch(hostSides.added, /kAXModeComplete|kScreenReader/);
  assert.ok(squash(container).includes("if (walking && !state->GetAccessibilityMode().has_mode(ui::AXMode::kNativeAPIs)) { return; }"));
  assert.ok(squash(container).includes("ui::kAXModeBasic | ui::AXMode::kFromPlatform"));
  assert.doesNotMatch(patchSides("content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm").added, /accessibilityFocusedUIElement|accessibilityHitTest/);
  assert.match(delegate, /#if BUILDFLAG\(IS_MAC\)\n(?:\s+\/\/[^\n]*\n)+\s+maybe_enable\("SonomaAccessibilityActivationRefinements",\s+"SonomaAccessibilityActivationRefinements"\);\n#endif\n/);
});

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
    const { cdp: hanging } = await open({ timeout: 30 });
    await assert.rejects(hanging.send("Target.getTargets"), (e) => e instanceof Unjudged && /did not answer Target\.getTargets/.test(e.message));
    const { socket: badSock, cdp: badCdp } = await open();
    badSock.send = () => { throw new Error("socket is closing"); };
    await assert.rejects(badCdp.send("Target.getTargets"), (e) => e instanceof Unjudged && /could not send Target\.getTargets/.test(e.message));
    const socket = { send() {}, close() {} };
    const opening = Cdp.open(profile, Date.now() + 5000, { connect: () => socket });
    await new Promise((r) => setImmediate(r));
    socket.onclose();
    await assert.rejects(opening, (e) => e instanceof Unjudged && /before the connection opened/.test(e.message));
    fs.rmSync(path.join(profile, "DevToolsActivePort"));
    await assert.rejects(Cdp.open(profile, Date.now() + 5000, { alive: () => false }), (e) => e instanceof Unjudged && /exited before it wrote DevToolsActivePort/.test(e.message));
  } finally {
    fs.rmSync(profile, { recursive: true, force: true });
  }
});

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
    } catch (e) { exit = e.status; stderr = String(e.stderr); }
    assert.equal(exit, 2, stderr);
    assert.match(stderr, /NOT JUDGED: the browser's CDP connection (closed|failed) with Target\.getTargets unanswered; the browser had exited \(exit 19, signal null\)/);
    const written = JSON.parse(fs.readFileSync(report, "utf8"));
    assert.equal(written.verdict, "NOT JUDGED");
    assert.equal(written.browser, "Mock/1");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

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
    assert.equal(deaf.exit, 1, deaf.stdout + deaf.stderr);
    assert.match(deaf.stdout, /FAIL level 1\./);
    assert.equal(deaf.report.verdict, "FAIL");
    assert.equal(raises.exit, 2);
    assert.match(raises.stderr, /NOT JUDGED: "isp" raised in the browser: mock/);
    assert.equal(nomode.exit, 2);
    assert.match(nomode.stderr, /NOT JUDGED: chrome:\/\/accessibility does not say whether "web" is on/);
    assert.equal(nosignal.exit, 2);
    assert.match(nosignal.stderr, /NOT JUDGED: level 4: macOS says neither Switch Control nor Voice Control is on/);
    assert.equal(forced.exit, 2);
    assert.match(forced.stderr, /NOT JUDGED: --force-renderer-accessibility turns the modes on/);
    assert.notEqual(nofocus.exit, 0);
    assert.deepEqual(nofocus.report.notJudged.map((line) => line.split(":")[0]), ["level 2, the application's focused element", "level 3a"]);
    for (const run of [raises, nomode, nosignal, forced, nofocus]) assert.doesNotMatch(run.stdout, /^PASS/m);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

function assertPackagedGoogleApiKeyContract(source) {
  const flat = squash(source);
  assert.match(flat, /ApiKeyCache& CreateLeakyApiKeyCacheInstance\(\) \{ static base::NoDestructor<ApiKeyCache> instance\(\[\]\(\) \{ DefaultApiKeys defaults = GetDefaultApiKeysFromDefinedValues\(\); #if BUILDFLAG\(IS_MAC\) \|\| BUILDFLAG\(IS_WIN\) static const base::NoDestructor<std::string> packaged_key\( ReadPackagedZanGoogleApiKey\(\)\); if \(!packaged_key->empty\(\)\) \{ defaults\.google_api_key = packaged_key->c_str\(\); \} #endif return defaults; \}\(\)\);/);
  assert.match(flat, /if \(!base::CommandLine::InitializedForCurrentProcess\(\) \|\| base::CommandLine::ForCurrentProcess\(\)->HasSwitch\("type"\)\) \{ return std::string\(\); \}/);
  assert.match(flat, /bool IsValidZanGoogleApiKey\(std::string_view value\) \{ if \(value\.size\(\) != 39 \|\| !value\.starts_with\("AIza"\)\) \{ return false; \} for \(char ch : value\.substr\(4\)\) \{ const bool ok = \(ch >= '0' && ch <= '9'\) \|\| \(ch >= 'A' && ch <= 'Z'\) \|\| \(ch >= 'a' && ch <= 'z'\) \|\| ch == '_' \|\| ch == '-'; if \(!ok\) \{ return false; \} \} return true; \}/);
  assert.match(flat, /const std::string\* key = dict->FindString\("googleApiKey"\); if \(!key \|\| !IsValidZanGoogleApiKey\(\*key\)\) \{ return std::string\(\); \}/);
  assert.match(flat, /#if BUILDFLAG\(IS_WIN\)[^#]* FILE\* fp = _wfsopen\(path\.value\(\)\.c_str\(\), L"rbN", _SH_DENYNO\); #else FILE\* fp = std::fopen\(path\.value\(\)\.c_str\(\), "rbe"\); #endif if \(!fp\) \{ return std::string\(\); \}/);
  assert.doesNotMatch(source, /#include\s+"(?:chrome|content)\//);
  assert.doesNotMatch(source, /SetVar|setenv|putenv|SetEnvironmentVariable/);
  assert.doesNotMatch(source, /LOG(?:_[A-Z_]+)?\s*\(|printf|f?puts\s*\(|fwrite|std::c(?:out|err|log)|OutputDebugString/);
  assert.doesNotMatch(source, /crash_?key|base::debug::Alias|DEBUG_ALIAS/i);
}

test("Chromium loads the packaged googleApiKey from zan-version.json once in the browser process", () => {
  assertPackagedGoogleApiKeyContract(postImage("google_apis/google_api_keys.cc"));
});

test("removing googleApiKey format validation, fallback, or browser-process-only guard fails the contract", () => {
  assertMutationsFail(assertPackagedGoogleApiKeyContract, [postImage("google_apis/google_api_keys.cc")], [
    [0, "if (!key || !IsValidZanGoogleApiKey(*key))", "if (!key)"],
    [0, 'value.size() != 39 || !value.starts_with("AIza")', "value.empty()"],
    [0, "if (!packaged_key->empty()) {\n      defaults.google_api_key = packaged_key->c_str();\n    }", "defaults.google_api_key = packaged_key->c_str();"],
    [0, 'base::CommandLine::ForCurrentProcess()->HasSwitch("type")', "false"],
    [0, "_SH_DENYNO)", "_SH_DENYWR)"],
    [0, 'L"rbN"', 'L"rb"'],
    [0, "return *key;", 'setenv("GOOGLE_API_KEY", key->c_str(), 1); return *key;'],
    [0, "return *key;", "LOG(ERROR) << *key; return *key;"],
    [0, "return *key;", 'SCOPED_CRASH_KEY_STRING64("zan", "key", *key); return *key;'],
  ]);
});

test("the Google API key judge distinguishes pass, fail, baseline, and unjudged without leaking the key", () => {
  const fakeKey = "AIza" + "x".repeat(35);
  const otherKey = "AIza" + "y".repeat(35);
  const makeNetLog = (urls) => JSON.stringify({
    constants: { logEventTypes: { URL_REQUEST_START_JOB: 1 } },
    events: urls.map((url) => ({ type: 1, params: { url } })),
  });
  const reqs = extractGoogleApiRequests(makeNetLog([`https://safebrowsing.googleapis.com/v4/threatListUpdates:fetch?key=${fakeKey}&$ct=application/x-protobuf`]));
  const pass = judgeGoogleApiKey({ requests: reqs, expectKey: fakeKey });
  assert.equal(pass.exit, 0);
  assert.doesNotMatch(JSON.stringify(pass), new RegExp(fakeKey));
  assert.match(pass.passed[0], /AIza\*\*\* \(len=39\)/);
  for (const bad of ["dummytoken", otherKey]) {
    const fail = judgeGoogleApiKey({ requests: extractGoogleApiRequests(makeNetLog([`https://safebrowsing.googleapis.com/v4/threatListUpdates:fetch?key=${bad}`])), expectKey: fakeKey });
    assert.equal(fail.exit, 1);
    assert.doesNotMatch(JSON.stringify(fail), new RegExp(`${fakeKey}|${otherKey}`));
  }
  assert.equal(judgeGoogleApiKey({ requests: extractGoogleApiRequests(makeNetLog(["https://safebrowsing.googleapis.com/v4/threatListUpdates:fetch?key=dummytoken"])), expectBaseline: true }).exit, 0);
  assert.equal(judgeGoogleApiKey({ requests: reqs, expectBaseline: true }).exit, 1);
  for (const args of [
    { requests: [], expectKey: fakeKey },
    { requests: [], expectBaseline: true },
    { requests: extractGoogleApiRequests(makeNetLog(["https://safebrowsing.googleapis.com/v4/threatListUpdates:fetch"])), expectKey: fakeKey },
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
    for (const [doc, want] of [[{ version: "0" }, ""], [{ googleApiKey: fakeKey }, fakeKey], [{ googleApiKey: `${fakeKey} ` }, ""], [{ googleApiKey: 7 }, ""]]) {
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
  assert.match(publicHeader, /virtual bool IsGpuCompositingDisabled\(\) const \{\s*return false;\s*\}/);
  assert.match(implHeader, /bool IsGpuCompositingDisabled\(\) const override;/);
  assert.match(squash(loaderCc), /bool IsWinGpuCompositingDisabled\(\) \{ if \(content::GpuDataManager::Initialized\(\)\) \{ auto\* gpu = content::GpuDataManager::GetInstance\(\); return !gpu \|\| gpu->IsGpuCompositingDisabled\(\); \}/);
  const remote = squash(remoteWinCc);
  hasAll(remote, ["public content::GpuDataManagerObserver", "gpu_data_observation_.Observe(gpu)"]);
  assert.match(remote, /WinGpuState QueryWinGpuState\(gpu::GpuChannelHost\* channel = nullptr\) \{ WinGpuState out; if \(IsWinGpuCompositingDisabled\(\)\) return out;/);
  assert.match(remote, /void OnGpuInfoUpdate\(\) override \{[^}]*IsWinGpuCompositingDisabled\(\)[^}]*TripPermanentFailure\(\s*WinRemoteFallbackReason::kGpuCompositingUnavailable\)/);
  assert.match(remote, /if \(!gpu_state\.compositing_available\) \{ ApplyDecision\(policy_\.TripPermanentFailure\(\s*WinRemoteFallbackReason::kGpuCompositingUnavailable\)\); return; \}/);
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
  assertMutationsFail(assertGpuCompositingDisabledContract, [
    postImage("content/public/browser/gpu_data_manager.h"),
    postImage("content/browser/gpu/gpu_data_manager_impl.h"),
    overlay("zan_invar_loader.cc"),
    overlay("zan_remote_gpu_win.cc"),
  ], [
    [0, "virtual bool IsGpuCompositingDisabled() const { return false; }", ""],
    [1, "bool IsGpuCompositingDisabled() const override;", "bool IsGpuCompositingDisabled() const;"],
    [2, "gpu->IsGpuCompositingDisabled()", "!gpu->HardwareAccelerationEnabled()"],
    [3, "gpu_data_observation_.Observe(gpu);", ""],
    [3, "if (!gpu_state.compositing_available)", "if (false)"],
  ]);
});

// DRM partition, command routing, EME frame eligibility, and Wave 4C-1 fallback/remember contracts (sole automated guard).
function assertMixedDrmTabHooksContract(prefs, view, cmds) {
  assert.ok(prefs.includes("zan::RegisterDrmTabProfilePrefs(registry);"));
  hasAll(view, ["zan::EnsureDrmTabStripObserver("]);
  inOrder(
    after(view, "void BrowserView::OnWidgetBoundsChanged(").split("void BrowserView::OnWindowBeginUserBoundsChange(")[0],
    "TryNotifyWindowBoundsChanged(new_bounds);",
    "#if BUILDFLAG(IS_WIN)",
    "zan::NotifyDrmTabBoundsChanged(browser_->GetTabStripModel());",
  );
  inOrder(
    after(view, "GetFrameView()->UpdateMinimumSize();"),
    "zan::NotifyDrmTabBoundsChanged(browser_->GetTabStripModel());",
  );
  const reloadGuard =
    "if (zan::DrmTabReload(new_tab, bypass_cache)) {\n" +
    "      if (tab == active_tab && !new_tab->FocusLocationBarByDefault()) {\n" +
    "        zan::DrmTabFocusPage(new_tab);\n" +
    "      }\n      continue;\n    }";
  inOrder(cmds.split("BrowserWindowInterface* OpenEmptyWindow(")[0], reloadGuard, "new_tab->Focus();");
  const canBack = after(cmds, "bool CanGoBack(content::WebContents*");
  inOrder(canBack, "if (zan::DrmTabCanGoBack(web_contents).value_or(false))", "BackWithoutHistory");
  inOrder(after(canBack, "BackToOpenerController::CanGoBackToOpener("),
    "if (zan::DrmTabCanGoBack(web_contents).value_or(false))", "web_contents->GetController().ShouldEnableBackButton()");
  const goBackGuard =
    "  auto* current = browser->GetTabStripModel()->GetActiveWebContents();\n" +
    "  if (current &&\n      disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&\n" +
    "      (zan::DrmTabCanGoBack(current).value_or(false) ||\n" +
    "       (!current->GetController().CanGoBack() &&\n" +
    "        zan::TabLifecycle::BackWithoutHistory(current, false).has_value()))) {\n    return;\n  }";
  inOrder(after(cmds, "void GoBack(BrowserWindowInterface*"), goBackGuard, "GetTabAndRevertIfNecessary(browser, disposition)",
    "if (zan::DrmTabGoBack(web_contents))", "if (web_contents->GetController().CanGoBack())");
  const triStateForward = "  if (auto can_forward = zan::DrmTabCanGoForward(web_contents)) {\n    return *can_forward;\n  }";
  inOrder(after(cmds, "bool CanGoForward(const BrowserWindowInterface* browser)").split("bool CanGoForward(content::WebContents*")[0], triStateForward, "web_contents->GetController().CanGoForward()");
  inOrder(after(cmds, "bool CanGoForward(content::WebContents*").split("bool ShouldEnableForwardButton(")[0], triStateForward, "web_contents->GetController().CanGoForward()");
  inOrder(after(cmds, "bool ShouldEnableForwardButton(").split("void GoForward(BrowserWindowInterface*")[0], triStateForward, "web_contents->GetController().ShouldEnableForwardButton()");
  const goFwdGuard =
    "  auto* current = browser->GetTabStripModel()->GetActiveWebContents();\n" +
    "  if (current &&\n      disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&\n" +
    "      zan::DrmTabCanGoForward(current).value_or(false)) {\n    return;\n  }";
  inOrder(after(cmds, "void GoForward(BrowserWindowInterface*").split("void GoForward(content::WebContents*")[0],
    goFwdGuard, "if (zan::DrmTabGoForward(tab->GetContents()))", "tab->GetContents()->GetController().GoForward();");
  inOrder(after(cmds, "void GoForward(content::WebContents*"), "if (zan::DrmTabGoForward(web_contents))", "web_contents->GetController().GoForward()");
  inOrder(after(cmds, "void Stop(BrowserWindowInterface* browser)"), "zan::DrmTabStop(wc)", "browser->GetTabStripModel()->GetActiveWebContents()->Stop()");
}

test("Mixed DRM Tab hooks wire prefs, BrowserView, and commands", () => {
  const base = [
    postImage("chrome/browser/prefs/browser_prefs.cc"),
    postImage("chrome/browser/ui/views/frame/browser_view.cc"),
    postImage("chrome/browser/ui/browser_commands.cc"),
  ];
  assertMixedDrmTabHooksContract(...base);
  const triState = "  if (auto can_forward = zan::DrmTabCanGoForward(web_contents)) {\n    return *can_forward;\n  }";
  const weakFwd = "  if (zan::DrmTabCanGoForward(web_contents).value_or(false)) {\n    return true;\n  }";
  assertMutationsFail(assertMixedDrmTabHooksContract, base, [
    [0, "zan::RegisterDrmTabProfilePrefs(registry);", ""],
    [1, "zan::EnsureDrmTabStripObserver(", "EnsureDrmTabStripObserverDisabled("],
    [1, "zan::NotifyDrmTabBoundsChanged(", "NotifyDrmTabBoundsChangedDisabled(", { nth: 0 }],
    [1, "zan::NotifyDrmTabBoundsChanged(", "NotifyDrmTabBoundsChangedDisabled(", { nth: 1 }],
    [2, "zan::DrmTabFocusPage(new_tab);", ""],
    [2, "if (zan::DrmTabCanGoBack(web_contents).value_or(false))", "if (false)", { nth: 0 }],
    [2, "if (zan::DrmTabCanGoBack(web_contents).value_or(false))", "if (false)", { nth: 1 }],
    [2, "disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&\n      (zan::DrmTabCanGoBack(current).value_or(false) ||", "(zan::DrmTabCanGoBack(current).value_or(false) ||"],
    [2, triState, weakFwd, { nth: 0 }],
    [2, triState, weakFwd, { nth: 1 }],
    [2, triState, weakFwd, { nth: 2 }],
    [2, "disposition != ui::mojom::WindowOpenDisposition::kCurrentTab &&\n      zan::DrmTabCanGoForward(current).value_or(false)) {", "zan::DrmTabCanGoForward(current).value_or(false)) {"],
    [2, "if (zan::DrmTabGoForward(tab->GetContents()))", "if (false)"],
    [2, "zan::DrmTabStop(wc)", "false"],
  ]);
});

function assertDrmEmeFailureSignalContract(observerHdr, binders, proxyH, proxyCc, metricsH, metricsCc, helperH, helperCc) {
  inOrder(squash(after(observerHdr, "EligibleDrmEmeWebContents(")),
    "!rfh || !rfh->IsActive() || !rfh->IsRenderFrameLive() || rfh->IsAdFrame()",
    "HasDrmEmeObserverHost(wc)", "rfh->GetOutermostMainFrame() != primary_main",
    "frame_origin.opaque() || main_origin.opaque()", "net::SchemefulSite(frame_origin) != net::SchemefulSite(main_origin)");
  inOrder(after(observerHdr, "void NotifyDrmEmeObserver("), "auto cb = host->on_signal;", "cb.Run(signal);");

  hasAll(binders, ['#include "content/public/browser/zan_drm_eme_observer.h"', "map->Add<media::mojom::MediaMetricsProvider>(&BindZanMediaMetricsProvider);"]);
  const binderFn = squash(after(binders, "void BindZanMediaMetricsProvider(").split("template <auto Method")[0]);
  hasAll(binderFn, [
    "save_stats_cb = rfh->GetSiteInstance() ->GetBrowserContext() ->GetVideoDecodePerfHistory() ->GetSaveCallback();",
    "if (GetContentClient()->browser()->IsShuttingDown()) { return true; } return !weak_rfh || weak_rfh->GetLifecycleState() == RenderFrameHost::LifecycleState::kPendingDeletion;",
    "return weak_rfh->delegate()->GetAutoPipInfo().auto_pip_reason;",
    "GetUserBrowserContext(*rfh)->IsOffTheRecord() ? media::MediaMetricsProvider::BrowsingMode::kIncognito : media::MediaMetricsProvider::BrowsingMode::kNormal",
    "rfh->IsOutermostMainFrame() ? media::MediaMetricsProvider::FrameStatus::kTopFrame : media::MediaMetricsProvider::FrameStatus::kNotTopFrame",
    "rfh->GetPage().last_main_document_source_id(), std::move(save_stats_cb), std::move(is_shutting_down_cb), std::move(auto_pip_reason_cb), std::move(receiver), std::move(eme_signal_cb)",
    "zan::DrmEmeSignalKind::kPipelineError", "zan::DrmEmeSignalKind::kWaitingForKeyStalled",
    "zan::DrmEmeSignalKind::kWaitingForKeyTeardown", "zan::DrmEmeSignalKind::kPlaybackHealthy",
  ]);
  inOrder(binderFn, "zan::EligibleDrmEmeWebContents(RenderFrameHost::FromID(rfh_id))", "zan::GetDrmEmeNavigationSerial(wc)");
  inOrder(binderFn, "if (*captured_serial == 0)", "zan::NotifyDrmEmeObserver(wc, signal)");

  assert.ok(proxyH.includes("void CreateCdmInternal("));
  inOrder(squash(after(proxyCc, "void MediaInterfaceProxy::CreateCdm(").split("void MediaInterfaceProxy::CreateCdmInternal(")[0]),
    "zan::EligibleDrmEmeWebContents(&render_frame_host())", "zan::GetDrmEmeNavigationSerial(wc)",
    "const bool cdm_created = static_cast<bool>(receiver);", "std::move(original_cb)",
    "zan::DrmEmeSignalKind::kCdmCreationResult", "signal.status_code = static_cast<int>(status);",
    "signal.cdm_created = cdm_created;", "zan::NotifyDrmEmeObserver(target_wc, signal);",
    "CreateCdmInternal(cdm_config, std::move(create_cdm_cb));");
  const onCdmCreated = after(proxyCc, "void MediaInterfaceProxy::CreateCdmInternal(");
  assert.ok(onCdmCreated.includes("CreateCdmInternal(cdm_config, std::move(callback));") && !onCdmCreated.includes("CreateCdm(cdm_config, std::move(callback));"));

  assert.ok(metricsH.includes("EmeSignalCallback eme_signal_cb = base::NullCallback()"));
  assert.ok(metricsCc.includes("constexpr base::TimeDelta kEmeWaitingForKeyStallTimeout = base::Seconds(6);"));
  const canReport = squash(after(metricsCc, "bool MediaMetricsProvider::CanReportWaitingForKeyFailure() const {").split("MediaMetricsProvider::EmeSignal MediaMetricsProvider::BuildEmeSignal(")[0]);
  assert.ok(canReport.includes("eme_observed_ && !eme_stall_reported_ && eme_signal_cb_ && uma_info_.is_eme && has_waiting_for_key_ && !uma_info_.has_reached_have_enough && time_to_first_frame_ == kNoTimestamp && (!media_info_.has_value() || media_info_->media_stream_type == mojom::MediaStreamType::kNone)"));
  assert.ok(!metricsCc.includes("has_ever_played") && !metricsCc.includes("SetHasPlayed"));
  inOrder(squash(after(metricsCc, "void MediaMetricsProvider::MaybeStartWaitingForKeyTimer() {").split("void MediaMetricsProvider::OnWaitingForKeyStallTimeout()")[0]),
    "!CanReportWaitingForKeyFailure()", "waiting_for_key_timer_.Start( FROM_HERE, kEmeWaitingForKeyStallTimeout,");
  inOrder(squash(after(metricsCc, "void MediaMetricsProvider::OnWaitingForKeyStallTimeout() {").split("void MediaMetricsProvider::NotifyEmePlaybackHealthy()")[0]),
    "!CanReportWaitingForKeyFailure()", "EmeSignalKind::kWaitingForKeyStalled");
  hasAll(after(metricsCc, "MediaMetricsProvider::~MediaMetricsProvider()").split("if (!IsInitialized())")[0],
    ["waiting_for_key_timer_.Stop();", "CanReportWaitingForKeyFailure()", "EmeSignalKind::kWaitingForKeyTeardown", "uma_info_.last_pipeline_status == PIPELINE_OK"]);
  inOrder(after(metricsCc, "uma_info_.last_pipeline_status = status.code();").split("void MediaMetricsProvider::OnFallback(")[0],
    "!media_info_.has_value() ||", "EmeSignalKind::kPipelineError");
  hasAll(metricsCc, ["uma_info_.has_reached_have_enough = true;\n  NotifyEmePlaybackHealthy();", "time_to_first_frame_ = elapsed;\n  NotifyEmePlaybackHealthy();"]);

  assert.ok(helperH.includes("DrmEmeDeferredFailureState deferred_eme_failure_;"));
  hasAll(helperCc, ["SetDrmEmeObserverHost(", "ClearDrmEmeObserverHost(web_contents());"]);
  inOrder(squash(after(helperCc, "void ZanDrmTabHelper::HandleShownChanged(bool shown) {").split("void ZanDrmTabHelper::OnDrmEmeSignal(")[0]),
    "if (!shown) { eme_defer_timer_.Stop(); deferred_eme_failure_.StashPendingOnHidden(); }",
    "TakeHiddenOnShown(eme_signal_serial_)", "else { CancelPendingEmeFailure(); }");
  assert.ok(after(helperCc, "void ZanDrmTabHelper::SetActiveInStrip(").split("void ZanDrmTabHelper::DidStartNavigation(")[0].includes("HandleShownChanged(*next);"));
  assert.ok(after(helperCc, "void ZanDrmTabHelper::OnVisibilityChanged(").split("void ZanDrmTabHelper::WebContentsDestroyed(")[0].includes("HandleShownChanged(*next);"));
  inOrder(squash(after(helperCc, "void ZanDrmTabHelper::DidFinishNavigation(").split("void ZanDrmTabHelper::DidUpdateAudioMutingState(")[0]),
    "const std::string next_media_scope = ComputeProtectedMediaScope(GurlToDrmUrl(handle->GetURL()));",
    "ShouldResetDrmEmeSerialOnNavigation( handle->IsSameDocument(), eme_last_origin_and_path_, next_origin_and_path, eme_last_media_scope_, next_media_scope)",
    "CancelPendingEmeFailure();", "eme_last_media_scope_ = next_media_scope;");
  assert.ok(after(helperCc, "void ZanDrmTabHelper::OnDetachingFromWindow(").split("std::unique_ptr<DrmContainerHost>")[0].includes("CancelPendingEmeFailure();"));
  const onSignal = after(helperCc, "void ZanDrmTabHelper::OnDrmEmeSignal(").split("void ZanDrmTabHelper::OnDeferredEmeFailureFired(")[0];
  inOrder(onSignal, "controller_->state() != DrmTabState::kChromium", "EvaluateDrmEmeSignal(input)",
    "DrmEmeSignalDecision::kDeferUntilShown", "DrmEmeSignalDecision::kDeferFailure", "DrmEmeSignalDecision::kReportNow");
  assert.ok(onSignal.includes("OnEmePlaybackFailure(controller_->navigation_serial());"));
  assert.ok(after(helperCc, "void ZanDrmTabHelper::OnDeferredEmeFailureFired(").split("void ZanDrmTabHelper::OnPrefsChanged(")[0].includes("OnEmePlaybackFailure(controller_->navigation_serial());"));
}

const drmEmeBase = () => [
  fs.readFileSync(path.join(root, "engine/overlay/content/public/browser/zan_drm_eme_observer.h"), "utf8"),
  postImage("content/browser/browser_interface_binders.cc"),
  postImage("content/browser/media/media_interface_proxy.h"),
  postImage("content/browser/media/media_interface_proxy.cc"),
  postImage("media/mojo/services/media_metrics_provider.h"),
  postImage("media/mojo/services/media_metrics_provider.cc"),
  overlay("zan_drm_tab_helper.h"),
  overlay("zan_drm_tab_helper.cc"),
];

test("browser-side EME failure hooks wire MediaInterfaceProxy and MediaMetricsProvider into ZanDrmTabHelper", () => {
  assertDrmEmeFailureSignalContract(...drmEmeBase());
});

test("weakening EME frame eligibility, binder parity, stall gates, or helper cancellation fails the contract", async () => {
  assertMutationsFail(assertDrmEmeFailureSignalContract, drmEmeBase(), [
    [0, "!rfh->IsRenderFrameLive() ||", ""],
    [0, "rfh->IsAdFrame()", "false"],
    [0, "net::SchemefulSite(frame_origin) != net::SchemefulSite(main_origin)", "false"],
    [0, "auto cb = host->on_signal;\n    cb.Run(signal);", "host->on_signal.Run(signal);"],
    [1, "&BindZanMediaMetricsProvider", "&RenderFrameHostImpl::BindMediaMetricsProviderReceiver"],
    [1, "media::MediaMetricsProvider::BrowsingMode::kIncognito", "media::MediaMetricsProvider::BrowsingMode::kNormal"],
    [1, "media::MediaMetricsProvider::FrameStatus::kNotTopFrame", "media::MediaMetricsProvider::FrameStatus::kTopFrame"],
    [3, "CreateCdmInternal(cdm_config, std::move(callback));", "CreateCdm(cdm_config, std::move(callback));"],
    [3, "signal.cdm_created = cdm_created;", ""],
    [5, "base::Seconds(6)", "base::Seconds(0)"],
    [5, "!uma_info_.has_reached_have_enough &&", ""],
    [5, "!uma_info_.has_reached_have_enough &&", "!uma_info_.has_ever_played && !uma_info_.has_reached_have_enough &&"],
    [5, "EmeSignalKind::kWaitingForKeyTeardown", "EmeSignalKind::kStarted"],
    [5, "!media_info_.has_value() ||", "", { all: true }],
    [7, "controller_->state() != DrmTabState::kChromium", "false"],
    [7, "++eme_signal_serial_;\n    CancelPendingEmeFailure();", "++eme_signal_serial_;"],
    [7, "ComputeProtectedMediaScope(GurlToDrmUrl(handle->GetURL()))", "std::string()"],
    [7, "OnEmePlaybackFailure(controller_->navigation_serial());", "OnEmePlaybackFailure(signal.navigation_serial);"],
    [7, "ClearDrmEmeObserverHost(web_contents());", "", { all: true }],
  ]);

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
      "content/browser/renderer_host/render_frame_host_impl.cc": `void RenderFrameHostImpl::BindMediaMetricsProviderReceiver(mojo::PendingReceiver<media::mojom::MediaMetricsProvider> receiver) {
  media::VideoDecodePerfHistory::SaveCallback save_stats_cb;
  if (GetSiteInstance()->GetBrowserContext()->GetVideoDecodePerfHistory()) { save_stats_cb = GetSiteInstance()->GetBrowserContext()->GetVideoDecodePerfHistory()->GetSaveCallback(); }
  auto is_shutting_down_cb = base::BindRepeating([](base::WeakPtr<RenderFrameHostImpl> rfh) {
    if (GetContentClient()->browser()->IsShuttingDown()) { return true; }
    return !rfh || rfh->GetLifecycleState() == LifecycleState::kPendingDeletion;
  }, weak_ptr_factory_.GetWeakPtr());
  media::MediaMetricsProvider::Create(
      GetUserBrowserContext(*this)->IsOffTheRecord() ? media::MediaMetricsProvider::BrowsingMode::kIncognito : media::MediaMetricsProvider::BrowsingMode::kNormal,
      IsOutermostMainFrame() ? media::MediaMetricsProvider::FrameStatus::kTopFrame : media::MediaMetricsProvider::FrameStatus::kNotTopFrame,
      GetPage().last_main_document_source_id(), std::move(save_stats_cb), std::move(is_shutting_down_cb), CreateAutoPipReasonCallback(), std::move(receiver));
}
media::PictureInPictureEventsInfo::AutoPipReasonCallback RenderFrameHostImpl::CreateAutoPipReasonCallback() {
  return base::BindRepeating([](base::WeakPtr<RenderFrameHostImpl> rfh) {
    if (rfh == nullptr) { return media::PictureInPictureEventsInfo::AutoPipReason::kUnknown; }
    return rfh->delegate()->GetAutoPipInfo().auto_pip_reason;
  }, weak_ptr_factory_.GetWeakPtr());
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
    for (const [from, to] of [
      ["GetUserBrowserContext(*this)->IsOffTheRecord()", "false"],
      ["GetAutoPipInfo().auto_pip_reason", "GetAutoPipInfo().reason"],
    ]) {
      fs.writeFileSync(rfhPath, origRfh.replace(from, to));
      assert.throws(() => verifyChildProbeBinding(tmp), /BindZanMediaMetricsProvider/);
    }
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

function assertDrmWave4CContract(helperCc, sidebarCc, splitHeaderCc, toastCc) {
  assert.ok(helperCc.includes("std::vector<base::WeakPtr<ZanDrmTabHelper>>& LiveDrmTabHelpers()") && !helperCc.includes("std::vector<ZanDrmTabHelper*>& LiveDrmTabHelpers()"));
  hasAll(helperCc, ["registry->RegisterListPref(kDrmTabOnDemandAllowlistPref);", "AppendCanonicalDomains(prefs, kDrmTabOnDemandAllowlistPref,"]);
  const ctorBody = after(helperCc, "ZanDrmTabHelper::ZanDrmTabHelper(").split("ZanDrmTabHelper::~ZanDrmTabHelper()")[0];
  assert.ok(ctorBody.includes("kDrmTabOnDemandAllowlistPref") && ctorBody.includes("pref_registrar_.Add(pref, cb)"));
  assert.ok(after(helperCc, "void ZanDrmTabHelper::ClearDrmAutoSwitchOnEme()").split("\n}\n")[0].includes("WritableProfile(web_contents())"));
  hasAll(after(helperCc, "base::DictValue BuildDrmSnapshotDict(").split("\n}\n")[0], ['d.Set("canReenter", snap.can_reenter);', 'd.Set("remembered", snap.remembered);']);
  hasAll(after(helperCc, "void ZanDrmTabHelper::RefreshSnapshot()").split("\n}\n")[0], ["ShouldEmitDrmFallbackToast(", "if (weak && should_toast && on_fallback_toast_)"]);
  hasAll(sidebarCc, ['method == "drmForgetChoice"', "helper->OnUserForgetChoice();", 'intent == kDrmCard ? "drmCard"', 'HideHostIntent("drmCard")', "DismissDrmRetryToastIfNotVisible(", "DismissToastIfActionTabRemoved("]);
  assert.ok(after(sidebarCc, "void ZanInvarSidebar::CloseTopToolbarPopups(").split("\n}\n")[0].split('HideHostIntent("siteControls")')[1].includes("if (weak && shell_view_"));
  assert.ok(after(sidebarCc, "void ZanInvarSidebar::OnTabStripModelChanged(").split("void ZanInvarSidebar::OnTabChangedAt(")[0].split('HideHostIntent("drmCard")')[1].includes("if (!weak_self) return;"));
  const fbToast = after(sidebarCc, "void ZanInvarSidebar::HandleDrmFallbackToast(").split("\n}\n")[0];
  hasAll(fbToast, ["IsActiveHostWindow()", "IsFullscreen()", "kZanToastDrmRetryAction", "FormatDrmFallbackToast(", "helper->GetWeakPtr()", "helper->CurrentRetryScopeKey()", "OnUserRetryFallbackToast("]);
  assert.ok(!fbToast.includes("active != browser_"));
  assert.ok(splitHeaderCc.includes('snap.Set("drm", BuildDrmSnapshotDict(drm->snapshot()));'));
  const splitDrmCard = after(splitHeaderCc, "case SplitHeaderIntent::kDrmCard:").split("void ResetSampling()")[0];
  assert.ok(splitDrmCard.includes("SessionTabHelper::IdForTab(wc).id()") && !splitDrmCard.includes("GetHandle().raw_value()") && !splitDrmCard.includes("ActivateTabAt("));
  assert.ok(after(splitHeaderCc, "case SplitHeaderIntent::kForward:").split("case SplitHeaderIntent::kReload:")[0].includes("ResolveSplitHeaderForwardAction("));
  hasAll(toastCc, ["ToastDurationMsForAction(action_kind_)", "ShouldDismissDrmRetryToastWhenNotVisible("]);
  assert.ok(after(toastCc, "void ZanToastWidget::DismissIfActionTab(").split("\n}\n")[0].includes("kZanToastDrmRetryAction"));
}

test("Wave 4C-1 wires DRM remember/forget, split-header card IDs, and fallback retry toasts", () => {
  const base = [
    overlay("zan_drm_tab_helper.cc"),
    overlay("zan_invar_sidebar.cc"),
    overlay("zan_invar_split_header.cc"),
    overlay("zan_toast_widget.cc"),
  ];
  assertDrmWave4CContract(...base);
  assertMutationsFail(assertDrmWave4CContract, base, [
    [0, "std::vector<base::WeakPtr<ZanDrmTabHelper>>& LiveDrmTabHelpers()", "std::vector<ZanDrmTabHelper*>& LiveDrmTabHelpers()"],
    [0, "registry->RegisterListPref(kDrmTabOnDemandAllowlistPref);", ""],
    [0, "void ZanDrmTabHelper::ClearDrmAutoSwitchOnEme() {\n  Profile* profile = WritableProfile(web_contents());", "void ZanDrmTabHelper::ClearDrmAutoSwitchOnEme() {\n  Profile* profile = ProfileFor(web_contents());"],
    [0, "if (weak && should_toast && on_fallback_toast_)", "if (should_toast && on_fallback_toast_)"],
    [1, "helper->OnUserForgetChoice();", ""],
    [1, "DismissDrmRetryToastIfNotVisible(", "DismissToastIfActionTab("],
    [1, "if (!source_wc || !shell_view_ || !IsActiveHostWindow()) return;", "if (!source_wc || !shell_view_) return;"],
    [2, "SessionTabHelper::IdForTab(wc).id()", "tab->GetHandle().raw_value()", { all: true }],
    [2, "ResolveSplitHeaderForwardAction(", "DrmTabCanGoForward("],
    [3, "ToastDurationMsForAction(action_kind_)", "ToastDurationMs(!action_kind_.empty())"],
    [3, "ShouldDismissDrmRetryToastWhenNotVisible(", "false && ("],
  ]);
});
