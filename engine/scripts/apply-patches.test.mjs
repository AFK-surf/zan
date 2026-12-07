import test from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const applyPatchesPath = path.join(scriptDir, "apply-patches.mjs");

const ALREADY_PATCHED_STUBS = {
  "chrome/VERSION": "MAJOR=159\nMINOR=0\nBUILD=8154\nPATCH=59\n",
  "chrome/browser/ui/tabs/tab_strip_prefs.cc": "// ZAN_DEFAULT_VERTICAL_TABS\n",
  "chrome/browser/ui/webui/chrome_web_ui_configs.cc": "// ZanShellUIConfig\n",
  "chrome/browser/ui/webui/BUILD.gn": '"//chrome/browser/ui/zan"\n',
  "chrome/browser/ui/startup/BUILD.gn": '"//chrome/browser/ui/zan:zan_switches"\n',
  "chrome/browser/ui/startup/infobar_utils.cc": "// ZAN_SUPPRESS_CRASH_BUBBLE_V2\n",
  "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc": "// IsPointInDraggableRegion\n",
  "chrome/browser/ui/BUILD.gn": '"//chrome/browser/ui/zan:zan_hooks"\n',
  "chrome/browser/ui/browser_command_controller.cc": "// zan::TryHandleBrowserShortcut\n",
  "chrome/browser/ui/views/frame/browser_view.cc": "// ZAN_WAVE5_PREHANDLE_KBD\n",
  "chrome/browser/global_keyboard_shortcuts_mac.mm": "// ZAN_MAC_CMD_K_SHORTCUT\n",
  "chrome/browser/ui/views/frame/browser_caption_button_container_win.h": "// SetZanCompactMode\n",
  "chrome/browser/ui/views/frame/browser_caption_button_container_win.cc": "// SetZanCompactMode\n",
  "chrome/browser/ui/views/frame/browser_frame_view_win.h": "// ZanCompactTopbarView\n",
  "chrome/browser/webauthn/chrome_web_authentication_delegate.cc": "// ZAN_TOUCHID_KEYCHAIN_GROUP\n",
  "chrome/browser/extensions/api/messaging/launch_context_posix.cc": "// ZAN_MAC_CHROME_NATIVE_MESSAGING_FALLBACK\n",
  "tools/grit/grit/node/message.py": "# ZAN_UI_BRANDING_STRINGS\n",
};

const M159_FRAME_BUILD_GN = `
source_set("frame") {
  deps = [
    "//chrome/browser/ui/web_applications",
    "//ui/base/dragdrop:types",
  ]
}
if (is_win) {
  source_set("browser_frame_view_win_impl") {
    sources = [ "browser_frame_view_win.cc" ]
    public_deps = [ ":browser_frame_view_win" ]

    deps = [
      ":browser_view_header",
    ]
  }
}
source_set("multi_contents_view_impl") {
  sources = [ "multi_contents_view.cc" ]
  public_deps = [ ":multi_contents_view" ]
  deps = [
    ":browser_view_header",
  ]
}
`;

const M159_MULTI_CONTENTS_VIEW_CC = `
#include "chrome/browser/ui/views/frame/browser_view.h"

void MultiContentsView::SetBackgroundRadii(const gfx::RoundedCornersF& radii) {
  if (radii == GetBackgroundRadii()) {
    return;
  }
  background_view_->SetRoundedCorners(radii);
  if (!IsInSplitView()) {
    GetActiveContentsContainerView()->SetRoundedCorners(radii);
    GetInactiveContentsContainerView()->SetRoundedCorners(
        gfx::RoundedCornersF());
  }
}

views::ProposedLayout MultiContentsView::CalculateProposedLayout(
    const views::SizeBounds& size_bounds) const {
  gfx::Rect available_space = gfx::Rect(width, height);
  const bool show_background =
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
  }
  return layouts;
}

void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
  if (!target_content_bounds_) {
    return;
  }
}

void MultiContentsView::UpdateContentsBorderAndOverlay() {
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
}
`;

const M159_CHROME_MAIN_DELEGATE_CC = `
#include "base/command_line.h"

std::optional<int> ChromeMainDelegate::BasicStartupComplete() {
  const bool is_browser = !command_line.HasSwitch(switches::kProcessType);
  return std::nullopt;
}
`;

const M159_CHROME_EXE_MAIN_MAC_C = `
#include <stdlib.h>

__attribute__((visibility("default"))) int main(int argc, char* argv[]) {
  int rv = ChromeMain(argc, argv);
  return rv;
}
`;

const M159_KEYCHAIN_PASSWORD_MAC_MM = `
const char kDefaultServiceName[] = "Chromium Safe Storage";
const char kDefaultAccountName[] = "Chromium";
`;

const M159_WIN_FRAME_V1 = `
#include "ui/events/event_observer.h"

// ZAN_COMPACT_TOPBAR_WIN
class BrowserFrameViewWin::ZanCompactTopbarView : public views::View {
 public:
  int trailing_inset_ = 0;
};

class BrowserFrameViewWin::ZanCompactHoverMonitor : public ui::EventObserver {
  void Start(gfx::NativeWindow native_window) {
    monitor_ = views::EventMonitor::CreateWindowMonitor(
        this, native_window,
        {ui::EventType::kMouseMoved, ui::EventType::kMousePressed});
  }
  void OnEvent(const ui::Event& event) override {
    if (!event.IsLocatedEvent()) {
      return;
    }
    if (event.type() == ui::EventType::kMousePressed) {
      if (frame_view_->zan_compact_revealed_ && !bar_visual.Contains(pt)) {
        hide_timer_.Stop();
        frame_view_->SetZanCompactTopbarRevealed(false);
      }
      return;
    }
  }
};
`;

const M159_WIN_FRAME_V3 = `
#include "ui/events/event_observer.h"
#include "ui/events/keycodes/keyboard_codes.h"

// ZAN_COMPACT_TOPBAR_WIN_V3
class BrowserFrameViewWin::ZanCompactHoverMonitor : public ui::EventObserver {
  void OnEvent(const ui::Event& event) override {
    if (event.type() == ui::EventType::kKeyPressed) {
      const ui::KeyEvent* key = event.AsKeyEvent();
      if (key->key_code() == ui::VKEY_T && key->IsAltDown() &&
          key->IsShiftDown() && !key->IsControlDown()) {
        hide_timer_.Stop();
      }
      return;
    }
  }
};
`;

function createFixtureTree(overrides) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-patches-test-"));
  const files = { ...ALREADY_PATCHED_STUBS, ...overrides };
  for (const [rel, content] of Object.entries(files)) {
    const full = path.join(dir, rel);
    fs.mkdirSync(path.dirname(full), { recursive: true });
    fs.writeFileSync(full, content, "utf8");
  }
  return dir;
}

function runApply(dir) {
  return execFileSync(process.execPath, [applyPatchesPath, dir], { encoding: "utf8" });
}

test("apply-patches.mjs cold-patches Wave 6/7 M159 targets and is 2x idempotent", () => {
  const dir = createFixtureTree({
    "chrome/browser/ui/views/frame/BUILD.gn": M159_FRAME_BUILD_GN,
    "chrome/browser/ui/views/frame/multi_contents_view.cc": M159_MULTI_CONTENTS_VIEW_CC,
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": M159_WIN_FRAME_V1,
    "chrome/app/chrome_main_delegate.cc": M159_CHROME_MAIN_DELEGATE_CC,
    "chrome/app/chrome_exe_main_mac.c": M159_CHROME_EXE_MAIN_MAC_C,
    "components/os_crypt/common/keychain_password_mac.mm": M159_KEYCHAIN_PASSWORD_MAC_MM,
  });
  try {
    const out1 = runApply(dir);
    assert.ok(out1.includes("All Zan overlays and hooks applied."));

    const frameGn = fs.readFileSync(path.join(dir, "chrome/browser/ui/views/frame/BUILD.gn"), "utf8");
    assert.ok(frameGn.includes("ZAN_FRAME_DEPS_V2"));
    assert.ok(frameGn.includes('"//chrome/browser/ui/zan:zan_hooks"'));

    const mcv = fs.readFileSync(path.join(dir, "chrome/browser/ui/views/frame/multi_contents_view.cc"), "utf8");
    assert.ok(mcv.includes("ZAN_ARC_INSET_FRAME_V1"));
    assert.ok(mcv.includes("GetInactiveContentsContainerView()->SetRoundedCorners("));
    assert.ok(mcv.includes("gfx::Insets::TLBR(zan_top_inset, 6, 6, 6)"));
    assert.ok(mcv.includes("kZanInsetCorners{10.0f}"));

    // V1 -> V2 -> V4 upgrade must preserve BOTH metadata AND Alt+Shift+Y + is_repeat + touch
    const winCc = fs.readFileSync(path.join(dir, "chrome/browser/ui/views/frame/browser_frame_view_win.cc"), "utf8");
    assert.ok(winCc.includes("ZAN_COMPACT_TOPBAR_WIN_V4"));
    assert.ok(winCc.includes("METADATA_HEADER(ZanCompactTopbarView, views::View)"));
    assert.ok(winCc.includes("BEGIN_METADATA(BrowserFrameViewWin, ZanCompactTopbarView)"));
    assert.ok(winCc.includes("ui::VKEY_Y"));
    assert.ok(winCc.includes("key->is_repeat()"));
    assert.ok(winCc.includes("ui::EventType::kTouchPressed"));

    const mainDel = fs.readFileSync(path.join(dir, "chrome/app/chrome_main_delegate.cc"), "utf8");
    assert.ok(mainDel.includes("ZAN_AUTO_PIP_FEATURE_V2"));
    assert.ok(mainDel.includes("BrowserInitiatedAutomaticPictureInPicture"));
    assert.ok(mainDel.includes("base::SplitStringPiece"));
    assert.ok(mainDel.includes('#include "base/base_switches.h"'));

    const exeMac = fs.readFileSync(path.join(dir, "chrome/app/chrome_exe_main_mac.c"), "utf8");
    assert.ok(exeMac.includes("ZAN_LAUNCHER_TRAMPOLINE_V1"));
    assert.ok(exeMac.includes('unsetenv("ZAN_LAUNCHER_DONE")'));

    const keychain = fs.readFileSync(path.join(dir, "components/os_crypt/common/keychain_password_mac.mm"), "utf8");
    assert.ok(keychain.includes("Zan Safe Storage"));

    // Second pass must be completely idempotent
    const out2 = runApply(dir);
    assert.ok(out2.includes("already patched: chrome/browser/ui/views/frame/multi_contents_view.cc"));
    assert.ok(out2.includes("already patched: chrome/browser/ui/views/frame/browser_frame_view_win.cc"));
    assert.ok(out2.includes("already patched: chrome/app/chrome_main_delegate.cc"));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("apply-patches.mjs upgrades Windows compact topbar V3 -> V4 cleanly", () => {
  const dir = createFixtureTree({
    "chrome/browser/ui/views/frame/BUILD.gn": "// ZAN_FRAME_DEPS_V2\n",
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_ARC_INSET_FRAME_V1\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": M159_WIN_FRAME_V3,
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V2\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
  });
  try {
    runApply(dir);
    const winCc = fs.readFileSync(path.join(dir, "chrome/browser/ui/views/frame/browser_frame_view_win.cc"), "utf8");
    assert.ok(winCc.includes("ZAN_COMPACT_TOPBAR_WIN_V4"));
    assert.ok(winCc.includes("ui::VKEY_Y"));
    assert.ok(winCc.includes("key->is_repeat()"));
    assert.ok(!winCc.includes("ui::VKEY_T"));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("apply-patches.mjs suppresses and acknowledges crash bubble across cold, main-patched, and V1-patched infobar_utils.cc", () => {
  const coldInfobar = `
#include "chrome/browser/ui/startup/google_api_keys_infobar_delegate.h"

void AddInfoBarsIfNecessary(Browser* browser, bool is_web_app) {
  if (!google_apis::HasAPIKeyConfigured()) {
    GoogleApiKeysInfoBarDelegate::Create();
  }
  const bool should_display_bubble =
      !is_web_app && HasPendingUncleanExit(browser->GetProfile());
}
`;
  const mainPatchedInfobar = `
#include "chrome/browser/ui/startup/google_api_keys_infobar_delegate.h"
#include "chrome/browser/ui/zan/zan_switches.h"

void AddInfoBarsIfNecessary(Browser* browser, bool is_web_app) {
  if (!zan::IsShellEnabled() && !google_apis::HasAPIKeyConfigured()) {  // ZAN_SUPPRESS_API_KEYS_INFOBAR
    GoogleApiKeysInfoBarDelegate::Create();
  }
  const bool should_display_bubble =
      !is_web_app && HasPendingUncleanExit(browser->GetProfile());
}
`;
  const v1PatchedInfobar = `
#include "chrome/browser/ui/startup/google_api_keys_infobar_delegate.h"
#include "chrome/browser/ui/zan/zan_switches.h"

void AddInfoBarsIfNecessary(Browser* browser, bool is_web_app) {
  if (!zan::IsShellEnabled() && !google_apis::HasAPIKeyConfigured()) {  // ZAN_SUPPRESS_API_KEYS_INFOBAR
    GoogleApiKeysInfoBarDelegate::Create();
  }
  const bool should_display_bubble =
      !is_web_app && !zan::IsShellEnabled() &&  // ZAN_SUPPRESS_CRASH_BUBBLE_V1
      HasPendingUncleanExit(browser->GetProfile());
}
`;
  const commonStubs = {
    "chrome/browser/ui/views/frame/BUILD.gn": "// ZAN_FRAME_DEPS_V2\n",
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_ARC_INSET_FRAME_V1\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": "// ZAN_COMPACT_TOPBAR_WIN_V4\n",
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V2\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
  };
  const outputs = [];
  for (const initial of [coldInfobar, mainPatchedInfobar, v1PatchedInfobar]) {
    const dir = createFixtureTree({
      ...commonStubs,
      "chrome/browser/ui/startup/infobar_utils.cc": initial,
    });
    try {
      runApply(dir);
      const out = fs.readFileSync(path.join(dir, "chrome/browser/ui/startup/infobar_utils.cc"), "utf8");
      assert.ok(out.includes('#include "chrome/browser/sessions/exit_type_service.h"'));
      assert.ok(out.includes('#include "chrome/browser/ui/zan/zan_switches.h"'));
      assert.ok(out.includes("ZAN_SUPPRESS_API_KEYS_INFOBAR"));
      assert.ok(out.includes("ZAN_SUPPRESS_CRASH_BUBBLE_V2"));
      assert.ok(out.includes("zan::IsTopToolbarHiddenByDefault()"));
      assert.ok(out.includes("ExitTypeService::GetInstanceForProfile(browser->GetProfile())"));
      assert.ok(out.includes("CreateCrashedLock()"));
      outputs.push(out);

      // Second pass is idempotent
      const log2 = runApply(dir);
      assert.ok(log2.includes("already patched: chrome/browser/ui/startup/infobar_utils.cc"));
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  }
  assert.strictEqual(outputs[1], outputs[0], "main-patched upgrade must be byte-identical to cold patch");
  assert.strictEqual(outputs[2], outputs[0], "V1-patched upgrade must be byte-identical to cold patch");
});
