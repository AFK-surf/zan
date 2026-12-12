// What the declared patches insert for the continue-session default and Route D member restore (#364) and the Peek
// entry points (#376), read from the new side of their hunks (the node applier checked the same text on fixtures).
import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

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
  for (const [first, then] of [["zan::ClaimDownloadForPeek(*params);", "b"], ["a", "missing"], ["b", "a"]]) {
    assert.throws(() => inOrder("a b", first, then), assert.AssertionError);
  }
});

test("Peek entry points: link context menu item and Alt+click download claim (#376)", () => {
  const menu = postImage("chrome/browser/renderer_context_menu/render_view_context_menu.cc");
  const download = postImage("chrome/browser/download/chrome_download_manager_delegate.cc");
  // the command id literal is the one the overlay policy owns; the declarations match the overlay and sit before the
  // anonymous namespace
  assert.equal(menu.match(/kZanOpenLinkInPeekCommandId = (\d+);/)[1], overlay("zan_peek_policy.h").match(/kZanOpenLinkInPeekCommandId = (\d+);/)[1]);
  assert.ok(menu.indexOf("}  // namespace zan\n\nnamespace {\n") > 0);
  const entry = overlay("zan_peek_entry_points.h");
  for (const [source, decls] of [[menu, [
    "bool ShouldOfferPeekForLink(content::WebContents* source, const GURL& link_url);",
    "bool OpenLinkInPeek(content::WebContents* source, const GURL& url, const content::Referrer& referrer, const std::optional<url::Origin>& initiator_origin);",
  ]], [download, [
    "void ClaimDownloadForPeek(const download::DownloadUrlParameters& params);",
    "bool TakeDownloadForPeek(content::WebContents* web_contents, const GURL& url);",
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
  assert.match(exec, /CreateReferrer\(params_\.link_url, params_\),\n\s+params_\.frame_origin\);/);
  const shown = after(menu, "void RenderViewContextMenu::RecordShownItem(int id, bool is_submenu) {");
  inOrder(shown, "kZanOpenLinkInPeekCommandId", "if (is_submenu)");
  // claim at the end of SanitizeDownloadParameters (after the SafeSearch URL rewrite), deny at the top of
  // CheckDownloadAllowed
  const sanitize = after(download, "      params->set_url(std::move(safe_url));");
  inOrder(sanitize, "zan::ClaimDownloadForPeek(*params);", "::OpenDownloadUsingPlatformHandler(");
  assert.match(after(download, "content::CheckDownloadAllowedCallback check_download_allowed_cb) {"),
    /CHECK_CURRENTLY_ON\(BrowserThread::UI, base::NotFatalUntil::M161\);\n  if \(content_initiated &&\n      zan::TakeDownloadForPeek\(web_contents_getter\.Run\(\), url\)\) \{\n    OnCheckDownloadAllowedFailed\(std::move\(check_download_allowed_cb\)\);\n    return;\n  \}/);
});

test("download hyperlink signal: mojom -> blink -> content -> DownloadUrlParameters (#376)", () => {
  // the last fields of DownloadURLParams (the hunk's header names the struct)
  assert.match(fs.readFileSync(path.join(root, "engine/patches/0007-peek-entry-points.patch"), "utf8"), /^@@ [^@]+ @@ struct DownloadURLParams \{$/m);
  assert.match(postImage("third_party/blink/public/mojom/frame/frame.mojom"),
    /  bool has_user_gesture = false;\n\n  \/\/ ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1[^]*  bool is_hyperlink_navigation = false;\n  mojo_base\.mojom\.TimeTicks input_start;\n\};\n/);
  // the click's input start rides FrameLoadRequest -> ResourceRequest
  const resource = postImage("third_party/blink/renderer/platform/loader/fetch/resource_request.h");
  assert.match(resource, /base::TimeTicks ZanInputStartTime\(\) const \{ return zan_input_start_time_; \}/);
  assert.match(resource, /  bool has_text_fragment_token_ : 1;\n  base::TimeTicks zan_input_start_time_;\n/);
  assert.match(postImage("third_party/blink/renderer/core/loader/frame_loader.cc"),
    /resource_request\.SetHasTextFragmentToken\(text_fragment_token\);\n  \/\/ ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1\n  resource_request\.SetZanInputStartTime\(request\.GetInputStartTime\(\)\);/);
  // only LocalFrame::DownloadURL sends the signal (image saves stay non-hyperlink)
  const frame = postImage("third_party/blink/renderer/core/frame/local_frame.cc");
  assert.equal(frame.split("is_hyperlink_navigation").length - 1, 1);
  assert.match(frame, /params->has_user_gesture = request\.HasUserGesture\(\);\n  \/\/ ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1\n  params->is_hyperlink_navigation =\n      request\.GetRequestContext\(\) ==\n      mojom::blink::RequestContextType::HYPERLINK;\n  params->input_start = request\.ZanInputStartTime\(\);\n\n  GetLocalFrameHostRemote\(\)\.DownloadURL/);
  const rfh = postImage("content/browser/renderer_host/render_frame_host_impl.cc");
  inOrder(rfh, "HasTransientUserActivation());", "parameters->set_is_hyperlink_navigation(");
  assert.match(rfh, /parameters->set_is_hyperlink_navigation\(\n      blink_parameters->is_hyperlink_navigation\);\n  parameters->set_input_start\(blink_parameters->input_start\);/);
  const params = postImage("components/download/public/common/download_url_parameters.h");
  assert.match(params, /void set_is_hyperlink_navigation\(bool is_hyperlink_navigation\) \{\n    is_hyperlink_navigation_ = is_hyperlink_navigation;\n  \}/);
  assert.match(params, /bool is_hyperlink_navigation\(\) const \{ return is_hyperlink_navigation_; \}/);
  assert.match(params, /  bool has_user_gesture_;\n  bool is_hyperlink_navigation_ = false;\n  base::TimeTicks input_start_;\n/);
  assert.match(params, /#include "base\/functional\/callback.h"\n#include "base\/time\/time.h"\n/);
  assert.match(params, /base::TimeTicks input_start\(\) const \{ return input_start_; \}/);
  // the overlay reads exactly these getters
  const entry = overlay("zan_peek_entry_points.cc");
  assert.ok(entry.includes(".is_hyperlink_navigation = params.is_hyperlink_navigation(),"));
  assert.ok(entry.includes("arm->Claim(params.input_start(),"));
});
