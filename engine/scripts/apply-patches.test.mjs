import test from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const applyPatchesPath = path.join(scriptDir, "apply-patches.mjs");
const applyPatchesSrc = fs.readFileSync(applyPatchesPath, "utf8");
const applyPatchesScriptHash = crypto.createHash("sha256").update(applyPatchesSrc, "utf8").update("6").digest("hex");
const APPLY_PATCH_MARKERS = Object.fromEntries(
  [...applyPatchesSrc.matchAll(/patchFile\(\s*"([^"]+)",\s*(?:'([^']+)'|"([^"]+)")/g)].map((m) => [m[1], m[2] ?? m[3]]),
);

// Read-only Chromium registrations consumed during both cold and warm apply.
const CHILD_BINDINGS = {
  "content/gpu/gpu_child_thread.cc":
    "ExposeInterfacesToBrowser(std::move(binders));",
  "content/child/child_thread_impl.cc":
    "ExposeChildInterfacesToBrowser(GetIOTaskRunner(), IsInBrowserProcess(), &binders);",
  "content/child/browser_exposed_child_interfaces.cc":
    `binders->Add<mojom::SyntheticTrialConfiguration>(
        &ChildProcessSyntheticTrialSyncer::Create,
        base::SequencedTaskRunner::GetCurrentDefault());`,
  "content/child/child_process_synthetic_trial_syncer.cc":
    `mojo::MakeSelfOwnedReceiver(std::make_unique<ChildProcessSyntheticTrialSyncer>(),
        std::move(receiver));`,
  "content/renderer/browser_exposed_renderer_interfaces.cc":
    `binders->Add<mojom::ResourceUsageReporter>(
        base::BindRepeating(&CreateResourceUsageReporter, render_thread),
        base::SingleThreadTaskRunner::GetCurrentDefault());`,
};

const ALREADY_PATCHED_STUBS = {
  "chrome/browser/ui/tabs/tab_strip_model.h": "// ZAN_TAB_LIFECYCLE\n",
  "chrome/browser/ui/navigator/browser_navigator.cc": "// ZAN_RELATED_TAB\n",
  "chrome/browser/ui/browser_commands.cc": "// ZAN_OPEN_EMPTY_WINDOW_PLACEHOLDER_V1\n",
  "chrome/browser/ui/browser_tabrestore.cc": "// ZAN_BIND_RESTORED_TAB\n",
  "chrome/browser/sessions/session_service_base.cc": "// ZAN_REBUILD_SESSION_PLACEMENT\n",
  "chrome/browser/sessions/session_restore.cc": "// ZAN_SESSION_RESTORE_EMPTY_PLACEHOLDER_V1\n",
  "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.h": "// LayoutZanSidebar(\n",
  "chrome/browser/ui/views/frame/layout/browser_view_tabbed_layout_impl.h": "// bool fully_expanded\n",
  "base/check.cc": "// ZAN_RELEASE_DUMP_SEVERITY\n",
  "chrome/VERSION": "MAJOR=159\nMINOR=0\nBUILD=8154\nPATCH=59\n",
  "chrome/browser/ui/tabs/tab_strip_prefs.cc": "// ZAN_DEFAULT_VERTICAL_TABS\n",
  "chrome/browser/prefs/session_startup_pref.cc": "// ZAN_DEFAULT_CONTINUE_SESSION\n",
  "chrome/browser/prefs/BUILD.gn": "# ZAN_PREFS_UTIL_ZAN_SWITCHES\n",
  "chrome/browser/ui/startup/startup_browser_creator.cc": "// ZAN_SINGLE_WINDOW_PROFILE_STARTUP\n",
  "chrome/browser/sessions/session_service.cc": "// ZAN_MEMBER_RESTORE_OWNED_BY_GROUP\n",
  "chrome/browser/ui/startup/BUILD.gn": '"//chrome/browser/ui/zan:zan_hooks"\n',
  "chrome/browser/ui/startup/infobar_utils.cc": "// ZAN_SUPPRESS_RECOVERY_PROMPTS_V3\n",
  "chrome/browser/ui/startup/startup_browser_creator_impl.cc": "// ZAN_STARTUP_EMPTY_PLACEHOLDER_V1\n",
  "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc": "// ZAN_VTS_MEMBER_BROWSER_V7\n",
  "chrome/browser/ui/BUILD.gn": "# ZAN_UI_BUILD_GN_V2\n",
  "chrome/browser/ui/tabs/BUILD.gn": "# ZAN_TAB_STRIP_IMPL_ZAN_HOOKS_V1\n",
  "chrome/browser/ui/tabs/tab_strip_model.cc": "// ZAN_KEEP_WINDOW_ON_LAST_TAB_CLOSE_V1\n",
  "chrome/browser/ui/browser_command_controller.cc": "// ZAN_SHORTCUT_INTERCEPT_V2\n",
  "chrome/browser/ui/views/frame/browser_view.cc": "// ZAN_HOST_TOOLBAR_OWNERSHIP\n",
  "chrome/browser/global_keyboard_shortcuts_mac.mm": "// ZAN_MAC_CMD_K_SHORTCUT\n",
  "chrome/browser/ui/views/frame/browser_caption_button_container_win.h": "// SetZanCompactMode\n",
  "chrome/browser/ui/views/frame/browser_caption_button_container_win.cc": "// SetZanCompactMode\n",
  "chrome/browser/ui/views/frame/browser_frame_view_win.h": "// ZAN_COMPACT_TOPBAR_WIN_H_V3\n",
  "chrome/browser/webauthn/chrome_web_authentication_delegate.cc": "// ZAN_TOUCHID_KEYCHAIN_GROUP\n",
  "chrome/browser/extensions/api/messaging/launch_context_posix.cc": "// ZAN_MAC_CHROME_NATIVE_MESSAGING_FALLBACK\n",
  "chrome/browser/ui/views/frame/layout/browser_view_tabbed_layout_impl.cc": "// ZAN_VTS_ZERO_DIP_SINGLE_REFLOW_V2\n",
  "tools/grit/grit/node/message.py": "# ZAN_UI_BRANDING_STRINGS\n",
  "chrome/browser/renderer_context_menu/render_view_context_menu.cc": "// ZAN_OPEN_LINK_IN_PEEK_V1\n",
  "chrome/browser/download/chrome_download_manager_delegate.cc": "// ZAN_ALT_CLICK_PEEK_V1\n",
  "third_party/blink/public/mojom/frame/frame.mojom": "// ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1\n",
  "third_party/blink/renderer/core/frame/local_frame.cc": "// ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1\n",
  "content/browser/renderer_host/render_frame_host_impl.cc": "// ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1\n",
  "components/download/public/common/download_url_parameters.h": "// ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1\n",
  "third_party/blink/renderer/platform/loader/fetch/resource_request.h": "// ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1\n",
  "third_party/blink/renderer/core/loader/frame_loader.cc": "// ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1\n",
};

const TABBED_LAYOUT_TARGET = `source_set("browser_view_tabbed_layout_impl") {
  deps = []
}

source_set("browser_frame_view") {
}`;

const M159_FRAME_BUILD_GN = `
${TABBED_LAYOUT_TARGET}
source_set("frame") {
  deps = [
    "//chrome/browser/ui/web_applications",
    "//ui/base/dragdrop:types",
  ]
}
source_set("browser_view") {
  sources = [ "browser_view.cc" ]
  public_deps = [ ":browser_view_header" ]
  deps = [
    ":browser_view_layout",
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
#include "ui/compositor/layer.h"

MultiContentsView::MultiContentsView(BrowserView* browser_view) {
  background_view_ =
      AddChildView(std::make_unique<MultiContentsBackgroundView>(browser_view));
  auto lens_overlay_view = std::make_unique<views::View>();
  lens_overlay_view_ = AddChildView(std::move(lens_overlay_view));
}

MultiContentsView::~MultiContentsView() {
  background_view_ = nullptr;
}

void MultiContentsView::OnThemeChanged() {
  views::View::OnThemeChanged();
  UpdateContentsBorderAndOverlay();
}

const gfx::RoundedCornersF& MultiContentsView::GetBackgroundRadii() const {
  return background_view_->GetRoundedCorners();
}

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
  layouts.child_layouts.emplace_back(lens_overlay_view_.get(),
                                     lens_overlay_view_->GetVisible(),
                                     gfx::Rect(width, height));
  return layouts;
}

void MultiContentsView::SetTargetContentBounds(
    std::optional<TargetContentBounds> target_content_bounds) {
  if (target_content_bounds_ == target_content_bounds) {
    return;
  }
  target_content_bounds_ = target_content_bounds;
}

void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
  if (!target_content_bounds_) {
    return;
  }
  if (!IsInSplitView()) {
    const auto outsets = -target_content_bounds_->clipped_area.ToOutsets();
    GetActiveContentsContainerView()->SetTargetContentBounds(outsets);
    GetInactiveContentsContainerView()->SetTargetContentBounds(std::nullopt);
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

const M159_WIN_FRAME_COMMON = `
constexpr base::TimeDelta kZanCompactHideDelay = base::Milliseconds(220);

BrowserFrameViewWin::~BrowserFrameViewWin() {
  zan_compact_hover_monitor_.reset();
}

void BrowserFrameViewWin::AddedToWidget() {
  if (zan::IsShellEnabled() && GetWidget()) {
    zan_compact_hover_monitor_ = std::make_unique<ZanCompactHoverMonitor>(this);
    zan_compact_hover_monitor_->Start(GetWidget()->GetNativeWindow());
  }
}

void BrowserFrameViewWin::RemovedFromWidget() {
  zan_compact_hover_monitor_.reset();
}

SkColor BrowserFrameViewWin::GetTitlebarColor() const {
  return GetFrameColor(BrowserFrameActiveState::kUseCurrent);
}

void BrowserFrameViewWin::UpdateZanCompactTopbarAppearance() {
  const SkColor bg = GetTitlebarColor();
  const SkColor fg = GetCaptionColor(BrowserFrameActiveState::kUseCurrent);
  const SkColor border =
      GetColorProvider()->GetColor(kColorToolbarContentAreaSeparator);
}

void BrowserFrameViewWin::SetZanCompactTopbarRevealed(bool revealed) {
  if (!IsZanCompactTopbarMode()) {
    revealed = false;
  }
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

int BrowserFrameViewWin::NonClientHitTest(const gfx::Point& point) {
  // Then see if the point is within any of the window controls.
  const gfx::Point local_point =
      ConvertPointToTarget(parent(), caption_button_container_, point);
  if (caption_button_container_->HitTestPoint(local_point)) {
    const int hit_test_result =
        caption_button_container_->NonClientHitTest(local_point);
    if (hit_test_result != HTNOWHERE) {
      return hit_test_result;
    }
  }
  return HTNOWHERE;
}

void BrowserFrameViewWin::LayoutCaptionButtons() {
  TRACE_EVENT0("views.frame", "BrowserFrameViewWin::LayoutCaptionButtons");
}

void BrowserFrameViewWin::LayoutClientView() {
  client_view_bounds_ = GetLocalBounds();
}
`;

const M159_WIN_FRAME_V1 = `
#include "chrome/browser/ui/zan/zan_switches.h"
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
${M159_WIN_FRAME_COMMON}`;

const M159_WIN_FRAME_V3 = `
#include "chrome/browser/ui/zan/zan_switches.h"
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
${M159_WIN_FRAME_COMMON}`;

function createFixtureTree(overrides) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-patches-test-"));
  const files = { ...CHILD_BINDINGS, ...ALREADY_PATCHED_STUBS, ...overrides };
  const stubState = {};
  for (const [rel, content] of Object.entries(files)) {
    const full = path.join(dir, rel);
    fs.mkdirSync(path.dirname(full), { recursive: true });
    fs.writeFileSync(full, content, "utf8");
    const marker = APPLY_PATCH_MARKERS[rel];
    if (marker && content.includes(marker)) {
      stubState[rel] = {
        marker,
        scriptHash: applyPatchesScriptHash,
        fileHash: crypto.createHash("sha256").update(content, "utf8").digest("hex"),
      };
    }
  }
  fs.writeFileSync(path.join(dir, ".zan-patch-state.json"), JSON.stringify(stubState, null, 2) + "\n", "utf8");
  return dir;
}

function runApply(dir) {
  return execFileSync(process.execPath, [applyPatchesPath, dir], { encoding: "utf8" });
}

test("cold apply detects a GPU binding moved off the main sequence", () => {
  const file = "content/child/browser_exposed_child_interfaces.cc";
  const dir = createFixtureTree({ [file]: CHILD_BINDINGS[file].replace(
      "base::SequencedTaskRunner::GetCurrentDefault()", "io_task_runner") });
  try {
    assert.throws(() => runApply(dir), /Recheck Zan child probe receiver sequence/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("release dump severity edits only the staged-check build guard and stays idempotent", () => {
  const original = [
    "LogSeverity GetDumpSeverity() {",
    "#if defined(OFFICIAL_BUILD)",
    "  return DCHECK_IS_ON() ? LOGGING_DCHECK : LOGGING_ERROR;",
    "#else",
    "  return LOGGING_FATAL;",
    "#endif",
    "}",
  ].join("\n");
  const dir = createFixtureTree({ ...APPLY_PATCH_MARKERS, "base/check.cc": original });
  try {
    const expected = original.replace("#if defined(OFFICIAL_BUILD)",
      "// ZAN_RELEASE_DUMP_SEVERITY\n#if defined(OFFICIAL_BUILD) || (!DCHECK_IS_ON() && defined(NDEBUG))");
    for (let pass = 0; pass < 3; ++pass) {
      runApply(dir);
      assert.equal(fs.readFileSync(path.join(dir, "base/check.cc"), "utf8"), expected);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

for (const [name, directive] of [
  ["extra condition", "#if defined(OFFICIAL_BUILD) && defined(OTHER)"],
  ["missing anchor", "#ifdef OFFICIAL_BUILD"],
  ["changed return", "#if defined(OFFICIAL_BUILD)\n  return LOGGING_FATAL;"],
]) {
  test(`release dump severity rejects ${name} without rewriting base/check.cc`, () => {
    const src = `LogSeverity GetDumpSeverity() {\n${directive}\n  return DCHECK_IS_ON() ? LOGGING_DCHECK : LOGGING_ERROR;\n}\n`;
    const dir = createFixtureTree({ ...APPLY_PATCH_MARKERS, "base/check.cc": src });
    try {
      assert.throws(() => runApply(dir), /Anchor not found \(base_check:release_dump_severity\)/);
      assert.equal(fs.readFileSync(path.join(dir, "base/check.cc"), "utf8"), src);
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  });
}

test("a Route D member never triggers Chromium's implicit first-window restore", () => {
  const service = [
    '#include "chrome/browser/sessions/session_service.h"',
    "",
    "bool ShouldTriggerSessionRestoreForBrowser(BrowserWindowInterface* browser) {",
    "#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN) || BUILDFLAG(IS_LINUX)",
    "  return true;",
    "}",
    "",
  ].join("\n");
  const dir = createFixtureTree({ ...APPLY_PATCH_MARKERS, "chrome/browser/sessions/session_service.cc": service });
  try {
    const want = service
      .replace('session_service.h"\n', 'session_service.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"\n')
      .replace("BrowserWindowInterface* browser) {\n",
        "BrowserWindowInterface* browser) {\n  // ZAN_MEMBER_RESTORE_OWNED_BY_GROUP\n" +
          "  if (zan::IsMemberBrowser(browser)) {\n    return false;\n  }\n");
    for (let pass = 0; pass < 2; ++pass) {
      runApply(dir);
      assert.equal(fs.readFileSync(path.join(dir, "chrome/browser/sessions/session_service.cc"), "utf8"), want);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("continue-session default and single-window profile startup cold-patch exactly and stay idempotent", () => {
  const startupPref = [
    '#include "chrome/browser/ui/ui_features.h"',
    '#include "chrome/common/pref_names.h"',
    '#include "components/pref_registry/pref_registry_syncable.h"',
    "",
    "// static",
    "SessionStartupPref::Type SessionStartupPref::GetDefaultStartupType() {",
    "#if BUILDFLAG(IS_CHROMEOS)",
    "  return SessionStartupPref::LAST;",
    "#else",
    "  return SessionStartupPref::DEFAULT;",
    "#endif",
    "}",
    "",
  ].join("\n");
  const prefsGn = [
    'source_set("util_impl") {',
    "  sources = [",
    '    "session_startup_pref.cc",',
    "  ]",
    "",
    "  deps = [",
    '    ":util",',
    '    "//base",',
    '    "//chrome/browser/accessibility",',
    "  ]",
    "}",
    "",
  ].join("\n");
  const creator = [
    '#include "chrome/browser/ui/startup/startup_browser_creator.h"',
    "",
    "#include <stddef.h>",
    "",
    "  // - All of the last opened profiles fail to initialize.",
    "  if (last_opened_profiles.empty() || was_windows_notification_launch) {",
    "    if (CanOpenProfileOnStartup(profile_info)) {",
    "",
  ].join("\n");
  const dir = createFixtureTree({
    ...APPLY_PATCH_MARKERS,
    "chrome/browser/prefs/session_startup_pref.cc": startupPref,
    "chrome/browser/prefs/BUILD.gn": prefsGn,
    "chrome/browser/ui/startup/startup_browser_creator.cc": creator,
  });
  try {
    const expected = {
      "chrome/browser/prefs/session_startup_pref.cc": startupPref
        .replace('#include "chrome/common/pref_names.h"\n',
          '#include "chrome/common/pref_names.h"\n#include "chrome/browser/ui/zan/zan_switches.h"\n')
        .replace("GetDefaultStartupType() {\n",
          "GetDefaultStartupType() {\n  // ZAN_DEFAULT_CONTINUE_SESSION\n" +
            "  if (zan::IsShellEnabled()) {\n    return SessionStartupPref::LAST;\n  }\n"),
      "chrome/browser/prefs/BUILD.gn": prefsGn.replace('    "//base",\n',
        '    "//base",\n    # ZAN_PREFS_UTIL_ZAN_SWITCHES\n    "//chrome/browser/ui/zan:zan_switches",\n'),
      "chrome/browser/ui/startup/startup_browser_creator.cc": creator
        .replace('startup_browser_creator.h"\n',
          'startup_browser_creator.h"\n#include "chrome/browser/ui/zan/zan_switches.h"\n')
        .replace("  if (last_opened_profiles.empty() || was_windows_notification_launch) {\n",
          "  // ZAN_SINGLE_WINDOW_PROFILE_STARTUP: open only the last used profile; the\n" +
            "  // others load, restoring only their last session, when switched to.\n" +
            "  if (last_opened_profiles.empty() || was_windows_notification_launch ||\n" +
            "      zan::IsShellEnabled()) {\n"),
    };
    for (let pass = 0; pass < 2; ++pass) {
      runApply(dir);
      for (const [rel, want] of Object.entries(expected)) {
        assert.equal(fs.readFileSync(path.join(dir, rel), "utf8"), want, `${rel} after pass ${pass + 1}`);
      }
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("apply-patches.mjs cold-patches Wave 6/7 M159 targets and is 2x idempotent", () => {
  const dir = createFixtureTree({
    "chrome/browser/ui/tabs/tab_strip_prefs.cc":
      "registry->RegisterBooleanPref(prefs::kVerticalTabsEnabled, false);\n",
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

    const tabPrefs = fs.readFileSync(path.join(dir, "chrome/browser/ui/tabs/tab_strip_prefs.cc"), "utf8");
    assert.ok(tabPrefs.includes('registry->RegisterBooleanPref("zan.top_toolbar_visible", false);'));

    const frameGn = fs.readFileSync(path.join(dir, "chrome/browser/ui/views/frame/BUILD.gn"), "utf8");
    assert.ok(frameGn.includes("ZAN_FRAME_DEPS_V6"));
    assert.ok(frameGn.includes("ZAN_FRAME_WIN_DEPS_V2"));
    assert.ok(frameGn.includes('"//chrome/browser/ui/zan:zan_hooks"'));
    assert.ok(frameGn.includes('"//chrome/browser/ui/zan:zan_inset_corners"'));

    const mcv = fs.readFileSync(path.join(dir, "chrome/browser/ui/views/frame/multi_contents_view.cc"), "utf8");
    assert.ok(mcv.includes("ZAN_ARC_INSET_FRAME_V5"));
    assert.ok(mcv.includes("IsZanBrowserFullscreen("));
    assert.ok(!mcv.includes("!browser_view_->IsFullscreen()"));
    assert.ok(mcv.includes("ZanMcvStates()"));
    assert.ok(mcv.includes("corner_masks->AttachToHost(this)"));
    assert.ok(mcv.includes("PopulateChildLayouts("));
    assert.ok(mcv.includes("SyncFromAppliedLayout("));
    assert.ok(mcv.includes("ComputeZanClipCorners("));
    assert.ok(mcv.includes("GetInactiveContentsContainerView()->SetRoundedCorners("));
    assert.ok(mcv.includes("gfx::Insets::TLBR(zan_top_inset, zan::kPageFrameInsetDip,"));

    // V1 -> V2 -> V4 -> V5 -> V6 -> V7 upgrade must preserve metadata, Alt+Shift+Y, touch, Space color, view ID & watchdog
    const winCc = fs.readFileSync(path.join(dir, "chrome/browser/ui/views/frame/browser_frame_view_win.cc"), "utf8");
    assert.ok(winCc.includes("ZAN_COMPACT_TOPBAR_WIN_V9"));
    assert.ok(winCc.includes("zan::GetFrameColorForBrowser(GetBrowserView()->browser())"));
    assert.ok(winCc.includes("SetID(zan::kZanCompactHeaderViewId)"));
    assert.ok(!winCc.includes("ZanCompactHeaderTargeter"));
    assert.ok(winCc.includes("OnHideTimerFired"));
    assert.ok(winCc.includes("ComputeCompactHeaderLogicalBounds"));
    assert.ok(winCc.includes("SetCanProcessEventsWithinSubtree(false)"));
    assert.ok(winCc.includes("CheckCompactExit"));
    assert.ok(winCc.includes("METADATA_HEADER(ZanCompactTopbarView, views::View)"));
    assert.ok(winCc.includes("BEGIN_METADATA(BrowserFrameViewWin, ZanCompactTopbarView)"));
    assert.ok(winCc.includes("ui::VKEY_Y"));
    assert.ok(winCc.includes("key->is_repeat()"));
    assert.ok(winCc.includes("ui::EventType::kTouchPressed"));
    assert.ok(!winCc.includes("title_label_"));
    // V9: the card's top corners are redrawn by tiles hanging under the bar.
    assert.ok(winCc.includes('#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"'));
    assert.ok(winCc.includes("card_cutout_.AttachToBar(this);"));
    assert.ok(winCc.includes("card_cutout_.Sync(bg_color);"));
    assert.ok(winCc.includes("zan::ZanBarCardCutout card_cutout_;"));

    const mainDel = fs.readFileSync(path.join(dir, "chrome/app/chrome_main_delegate.cc"), "utf8");
    assert.ok(mainDel.includes("ZAN_AUTO_PIP_FEATURE_V3"));
    assert.ok(mainDel.includes("BrowserInitiatedAutomaticPictureInPicture"));
    assert.ok(mainDel.includes("OverlayScrollbar:mode/device"));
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

test("apply-patches.mjs upgrades Windows compact topbar V8 -> V9: card cutout under the bar, nothing else moved", () => {
  const v8 = `
#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

// ZAN_COMPACT_TOPBAR_WIN_V8
// Floating auto-reveal compact titlebar strip.
namespace {
void ResetCompactLayerState(ui::Layer* layer) {}
}  // namespace

class BrowserFrameViewWin::ZanCompactTopbarView : public views::View {
 public:
  ZanCompactTopbarView() {
    SetID(zan::kZanCompactHeaderViewId);
    SetVisible(false);
  }
  void UpdateAppearance(SkColor bg_color) {}
};

class BrowserFrameViewWin::ZanCompactHoverMonitor : public ui::EventObserver {
  // V8_MONITOR_BODY_KEPT
};

SkColor BrowserFrameViewWin::GetFrameColor(
    BrowserFrameActiveState active_state) const {
  return BrowserFrameView::GetFrameColor(active_state);
}
// V8_TAIL_KEPT
`;
  const dir = createFixtureTree({
    "chrome/browser/ui/views/frame/BUILD.gn": "// ZAN_FRAME_DEPS_V6\n",
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_EMPTY_TAB_HIDE_CONTENT_V4\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": v8,
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V3\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
  });
  try {
    runApply(dir);
    const winCc = fs.readFileSync(path.join(dir, "chrome/browser/ui/views/frame/browser_frame_view_win.cc"), "utf8");
    assert.ok(winCc.includes("// ZAN_COMPACT_TOPBAR_WIN_V9"));
    assert.ok(!winCc.includes("ZAN_COMPACT_TOPBAR_WIN_V8"));
    assert.ok(
      winCc.includes(
        '#include "chrome/browser/ui/zan/zan_compact_header_policy.h"\n#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"\n',
      ),
    );
    assert.equal(winCc.split("class BrowserFrameViewWin::ZanCompactTopbarView").length, 2);
    assert.equal(winCc.split("class BrowserFrameViewWin::ZanCompactHoverMonitor").length, 2);
    assert.ok(winCc.includes("card_cutout_.AttachToBar(this);"));
    assert.ok(winCc.includes("card_cutout_.Sync(bg_color);"));
    assert.ok(winCc.includes("static_assert(zan::kZanCompactTopbarHeight % zan::kZanInsetPieceGrid == 0);"));
    assert.ok(winCc.includes("// V8_MONITOR_BODY_KEPT"));
    assert.ok(winCc.includes("// V8_TAIL_KEPT"));
    const out2 = runApply(dir);
    assert.ok(out2.includes("already patched: chrome/browser/ui/views/frame/browser_frame_view_win.cc"));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("apply-patches.mjs upgrades Windows compact topbar V3 -> V7 cleanly", () => {
  const dir = createFixtureTree({
    "chrome/browser/ui/views/frame/BUILD.gn": "// ZAN_FRAME_DEPS_V6\n",
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_EMPTY_TAB_HIDE_CONTENT_V4\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": M159_WIN_FRAME_V3,
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V3\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
  });
  try {
    runApply(dir);
    const winCc = fs.readFileSync(path.join(dir, "chrome/browser/ui/views/frame/browser_frame_view_win.cc"), "utf8");
    assert.ok(winCc.includes("ZAN_COMPACT_TOPBAR_WIN_V9"));
    assert.ok(winCc.includes("SetID(zan::kZanCompactHeaderViewId)"));
    assert.ok(!winCc.includes("ZanCompactHeaderTargeter"));
    assert.ok(winCc.includes("OnHideTimerFired"));
    assert.ok(winCc.includes("ComputeCompactHeaderLogicalBounds"));
    assert.ok(winCc.includes("SetCanProcessEventsWithinSubtree(false)"));
    assert.ok(winCc.includes("CheckCompactExit"));
    assert.ok(winCc.includes("ui::VKEY_Y"));
    assert.ok(winCc.includes("key->is_repeat()"));
    assert.ok(!winCc.includes("ui::VKEY_T"));
    assert.ok(winCc.includes("card_cutout_.Sync(bg_color);"));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("apply-patches.mjs suppresses native crash recovery prompts across supported infobar inputs", () => {
  const coldInfobar = `
#include "chrome/browser/ui/startup/google_api_keys_infobar_delegate.h"

void AddInfoBarsIfNecessary(Browser* browser, bool is_web_app, bool is_post_crash_launch) {
  if (!google_apis::HasAPIKeyConfigured()) {
    GoogleApiKeysInfoBarDelegate::Create();
  }
  const bool should_display_bubble =
      !is_web_app && HasPendingUncleanExit(browser->GetProfile());
  if (base::FeatureList::IsEnabled(features::kSessionRestoreInfobar)) {
    ShowRestoreInfoBar();
  }
}
`;
  const mainPatchedInfobar = `
#include "chrome/browser/ui/startup/google_api_keys_infobar_delegate.h"
#include "chrome/browser/ui/zan/zan_switches.h"

void AddInfoBarsIfNecessary(Browser* browser, bool is_web_app, bool is_post_crash_launch) {
  if (!zan::IsShellEnabled() && !google_apis::HasAPIKeyConfigured()) {  // ZAN_SUPPRESS_API_KEYS_INFOBAR
    GoogleApiKeysInfoBarDelegate::Create();
  }
  const bool should_display_bubble =
      !is_web_app && HasPendingUncleanExit(browser->GetProfile());
  if (base::FeatureList::IsEnabled(features::kSessionRestoreInfobar)) {
    ShowRestoreInfoBar();
  }
}
`;
  const v1PatchedInfobar = `
#include "chrome/browser/ui/startup/google_api_keys_infobar_delegate.h"
#include "chrome/browser/ui/zan/zan_switches.h"

void AddInfoBarsIfNecessary(Browser* browser, bool is_web_app, bool is_post_crash_launch) {
  if (!zan::IsShellEnabled() && !google_apis::HasAPIKeyConfigured()) {  // ZAN_SUPPRESS_API_KEYS_INFOBAR
    GoogleApiKeysInfoBarDelegate::Create();
  }
  const bool should_display_bubble =
      !is_web_app && !zan::IsShellEnabled() &&  // ZAN_SUPPRESS_CRASH_BUBBLE_V1
      HasPendingUncleanExit(browser->GetProfile());
  if (base::FeatureList::IsEnabled(features::kSessionRestoreInfobar)) {
    ShowRestoreInfoBar();
  }
}
`;
  const commonStubs = {
    "chrome/browser/ui/views/frame/BUILD.gn": "// ZAN_FRAME_DEPS_V6\n",
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_EMPTY_TAB_HIDE_CONTENT_V4\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": "// ZAN_COMPACT_TOPBAR_WIN_V9\n",
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V3\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
  };
  const startup = "chrome/browser/ui/startup/startup_browser_creator_impl.cc";
  commonStubs[startup] = `#include "chrome/browser/ui/startup/startup_browser_creator_impl.h"
  SessionRestore::BehaviorBitmask restore_options =
      restore_tabbed_browser ? SessionRestore::RESTORE_BROWSER : 0;
  BrowserWindowInterface* browser = RestoreOrCreateBrowser(
      tabs, behavior, restore_options, process_startup, is_post_crash_launch);
  browser = OpenTabsInBrowser(
      browser, process_startup,
      (tabs.empty()
           ? StartupTabs({StartupTab(chrome::ChromeUINewTabURLAsGURL())})
           : tabs),
      (behavior == BrowserOpenBehavior::USE_EXISTING_AND_OVERWRITE_ACTIVE_TAB
           ? (TabOverWrite::kYes)
           : (TabOverWrite::kNo)));
  bool first_tab = true;
  bool process_headless_commands = headless::ShouldProcessHeadlessCommands();
  for (auto& tab : tabs) {
  }
    if (!browser->GetTabStripModel()->count()) {
      chrome::AddTabAt(browser, GURL(), -1, true);
    } else {
      browser->GetTabStripModel()->ActivateTabAt(0);
    }
    return {StartupTabs({StartupTab(chrome::ChromeUINewTabURLAsGURL())}),
            launch_result};
    if (prefs_tabs_originally_empty) {
      AppendTabs(provider.GetNewTabPageTabs(*command_line_, profile_), &tabs);
    }
`;
  const outputs = [];
  for (const initial of [coldInfobar, mainPatchedInfobar, v1PatchedInfobar]) {
    const dir = createFixtureTree({
      ...commonStubs,
      "chrome/browser/ui/startup/infobar_utils.cc": initial,
    });
    try {
      runApply(dir);
      const out = fs.readFileSync(path.join(dir, "chrome/browser/ui/startup/infobar_utils.cc"), "utf8");
      assert.ok(out.includes("ZAN_SUPPRESS_API_KEYS_INFOBAR"));
      assert.ok(out.includes("zan::IsTopToolbarHiddenByDefault()"));
      assert.ok(out.includes("!(zan_suppress_crash_bubble && is_post_crash_launch)"));
      assert.ok(out.includes("CreateCrashedLock()"));
      const launch = fs.readFileSync(path.join(dir, startup), "utf8");
      assert.match(launch, /PlanCrashStartup\([\s\S]+?SYNCHRONOUS_RESTORE;[\s\S]+?restore_options =[\s\S]+?RestoreOrCreateBrowser\(/);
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

test("apply-patches.mjs Wave 9 Unit 0 member-browser patches are byte-identical across cold and upgrade states", () => {
  const resizeFixture = `void VerticalTabStripRegionView::OnResize(int resize_amount, bool done_resizing) {
  CHECK(tab_strip_view());
  tab_strip_view()->SetIsAnimatingSize(!done_resizing);
    starting_width_on_resize_ = width();
  if (!new_state.collapsed) {
    new_state.uncollapsed_width = 240;
  }
  target_collapse_state_ = new_state;
}
void VerticalTabStripRegionView::OnCollapseStateChanged() {
  resize_area_width_ = collapsed ? kCollapsedResizeAreaWidth : kResizeAreaWidth;
}`;
  const coldVts = `
#include "chrome/browser/ui/views/frame/shadow_frame_view.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/events/event.h"

namespace {
constexpr int kKeyboardResizeWidth = 50;
constexpr int kExpandOnHoverShadowElevation = 4;
constexpr ShadowFrameView::ShadowAlpha kExpandOnHoverShadowAlpha(
    {.light_key = 0.3,
     .light_ambient = 0.0,
     .dark_key = 0.6,
     .dark_ambient = 0.0});
}

VerticalTabStripRegionView::VerticalTabStripRegionView() {
  resize_area_ = AddChildView(std::make_unique<views::ResizeArea>(this));
  shadow_frame_ = AddChildView(std::make_unique<ShadowFrameView>(
      kExpandOnHoverShadowElevation, kExpandOnHoverShadowAlpha));
}

VerticalTabStripRegionView::~VerticalTabStripRegionView() {
}

void VerticalTabStripRegionView::AddedToWidget() {
  if (GetFocusManager()) {
    GetFocusManager()->AddFocusChangeListener(&focus_listener_);
  }
}

void VerticalTabStripRegionView::RemovedFromWidget() {
}

bool VerticalTabStripRegionView::IsPositionInWindowCaption(const gfx::Point& point) {
  if (resize_area_->GetVisible() && IsHitInView(resize_area_, point)) {
    return false;
  }
  return false;
}

gfx::Size VerticalTabStripRegionView::GetMinimumSize() const {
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
}

void VerticalTabStripRegionView::SetToolbarHeight(int toolbar_height) {
  top_button_container_->SetToolbarHeightForLayout(toolbar_height);
}

void VerticalTabStripRegionView::SetCaptionWidth(int caption_button_width) {
  top_button_container_->SetCaptionButtonWidthForLayout(caption_button_width);
}

void VerticalTabStripRegionView::Layout() {
  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,
                                        0, resize_area_width_, height()));
  resize_area_->SetVisible(ShouldShowResizeArea());
}

${resizeFixture}

bool VerticalTabStripRegionView::ShouldShowResizeArea() const {
  return true;
}

void VerticalTabStripRegionView::HandleMouseExited() {
  UpdateExpandOnHoverState(false);
}

void VerticalTabStripRegionView::UpdateExpandOnHoverState(std::optional<bool> hovered) {
  if (!state_controller_->ShouldDisplayVerticalTabs() ||
      !state_controller_->IsCollapsed()) {
    return;
  }
  if (keep_current_state_lock_count_ > 0) {
    return;
  }
  const bool should_expand =
      !suppress_expand_on_hover_ &&
      state_controller_->IsExpandOnHoverEnabled() &&
      hovered.value_or(false);
}

void VerticalTabStripRegionView::OnMouseVelocityHeuristicInterval() {
  const bool should_expand =
      state_controller_->IsExpandOnHoverEnabled() &&
      IsMouseHovered();
}

void VerticalTabStripRegionView::RequestCollapse(bool collapse) {
  target_collapse_state_.collapsed = collapse;
  if (collapse) {
    suppress_expand_on_hover_ = IsCollapseButtonHovered();
    ResetExpandOnHoverTimers();
  } else {
    suppress_expand_on_hover_ = false;
  }
}

void VerticalTabStripRegionView::AnimateExpandOnHover(bool expand) {
  is_expanded_on_hover_ = expand;
  ResetExpandOnHoverTimers();
}
`;

  const preUnit0Vts = `
#include "chrome/browser/ui/views/frame/shadow_frame_view.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/events/event.h"

namespace {
constexpr int kKeyboardResizeWidth = 50;
constexpr int kExpandOnHoverShadowElevation = 4;
constexpr ShadowFrameView::ShadowAlpha kExpandOnHoverShadowAlpha(
    {.light_key = 0.3,
     .light_ambient = 0.0,
     .dark_key = 0.6,
     .dark_ambient = 0.0});
}

VerticalTabStripRegionView::VerticalTabStripRegionView() {
  resize_area_ = AddChildView(std::make_unique<views::ResizeArea>(this));
  if (zan::IsShellEnabled()) {
    auto* zan_shell = AddChildView(std::make_unique<zan::ZanShellView>(
        browser_view->browser(), state_controller_));
    zan_shell->SetProperty(views::kViewIgnoredByLayoutKey, true);
  }

  shadow_frame_ = AddChildView(std::make_unique<ShadowFrameView>(
      kExpandOnHoverShadowElevation, kExpandOnHoverShadowAlpha));
}

VerticalTabStripRegionView::~VerticalTabStripRegionView() {
}

void VerticalTabStripRegionView::AddedToWidget() {
  if (GetFocusManager()) {
    GetFocusManager()->AddFocusChangeListener(&focus_listener_);
  }
}

void VerticalTabStripRegionView::RemovedFromWidget() {
}

bool VerticalTabStripRegionView::IsPositionInWindowCaption(const gfx::Point& point) {
  if (resize_area_->GetVisible() && IsHitInView(resize_area_, point)) {
    return false;
  }

  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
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
  }
  return false;
}

gfx::Size VerticalTabStripRegionView::GetMinimumSize() const {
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
}

void VerticalTabStripRegionView::SetToolbarHeight(int toolbar_height) {
  top_button_container_->SetToolbarHeightForLayout(toolbar_height);
  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    zan_shell->SetToolbarHeightInset(toolbar_height);
  }
}

void VerticalTabStripRegionView::SetCaptionWidth(int caption_button_width) {
  top_button_container_->SetCaptionButtonWidthForLayout(caption_button_width);
  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    zan_shell->SetCaptionWidthInset(caption_button_width);
  }
}

void VerticalTabStripRegionView::Layout() {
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

  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,
                                        0, resize_area_width_, height()));
  resize_area_->SetVisible(ShouldShowResizeArea());
}

${resizeFixture}

bool VerticalTabStripRegionView::ShouldShowResizeArea() const {
  return true;
}

void VerticalTabStripRegionView::HandleMouseExited() {
  UpdateExpandOnHoverState(false);
}

void VerticalTabStripRegionView::UpdateExpandOnHoverState(std::optional<bool> hovered) {
  if (!state_controller_->ShouldDisplayVerticalTabs() ||
      !state_controller_->IsCollapsed()) {
    return;
  }
  if (keep_current_state_lock_count_ > 0) {
    return;
  }
  const bool should_expand =
      !suppress_expand_on_hover_ &&
      state_controller_->IsExpandOnHoverEnabled() &&
      hovered.value_or(false);
}

void VerticalTabStripRegionView::OnMouseVelocityHeuristicInterval() {
  const bool should_expand =
      state_controller_->IsExpandOnHoverEnabled() &&
      IsMouseHovered();
}

void VerticalTabStripRegionView::RequestCollapse(bool collapse) {
  target_collapse_state_.collapsed = collapse;
  if (collapse) {
    suppress_expand_on_hover_ = IsCollapseButtonHovered();
    ResetExpandOnHoverTimers();
  } else {
    suppress_expand_on_hover_ = false;
  }
}

void VerticalTabStripRegionView::AnimateExpandOnHover(bool expand) {
  is_expanded_on_hover_ = expand;
  ResetExpandOnHoverTimers();
}
`;

  const preUnit0FrameGn = `
${TABBED_LAYOUT_TARGET}
source_set("frame") {
  deps = [
    "//chrome/browser/ui/web_applications",
    "//chrome/browser/ui/zan",
    "//ui/base/dragdrop:types",
  ]
}
source_set("browser_view") {
  sources = [ "browser_view.cc" ]
  public_deps = [ ":browser_view_header" ]
  deps = [
    ":browser_view_layout",
  ]
}
if (is_win) {
  source_set("browser_frame_view_win_impl") {
    sources = [ "browser_frame_view_win.cc" ]
    public_deps = [ ":browser_frame_view_win" ]

    deps = [
      # ZAN_FRAME_WIN_DEPS
      "//chrome/browser/ui/zan:zan_switches",
      "//ui/events",
      ":browser_view_header",
    ]
  }
}
source_set("multi_contents_view_impl") {
  sources = [ "multi_contents_view.cc" ]
  public_deps = [ ":multi_contents_view" ]
  deps = [
    # ZAN_FRAME_DEPS_V2
    "//chrome/browser/ui/zan:zan_hooks",
    ":browser_view_header",
  ]
}
`;

  const commonStubs = {
    "chrome/browser/ui/views/frame/browser_view.cc": `#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_switches.h"
bool BrowserView::IsToolbarVisible() const {
  if (ShouldDrawVerticalTabStrip() && zan::IsTopToolbarHiddenForBrowser(browser_)) {
    return false;
  }
  return toolbar_;
}
bool BrowserView::ShouldDrawTabStrip() const {
  if (!WindowFeatureController::From(browser_)->SupportsWindowFeature(
          WindowFeatureController::WindowFeature::kFeatureTabStrip)) {
    return false;
  }
  return true;
}
// ZAN_WAVE5_PREHANDLE_KBD
  if (zan::IsShellEnabled()) {
    if (is_internal_or_blank && !keyboard_locked &&
        (modifiers & blink::WebInputEvent::kIsAutoRepeat) == 0 &&
        event.windows_key_code == ui::VKEY_K &&
        (modifiers & kZanShortcutMask) == kZanExpectedModifier &&
        zan::TryHandleBrowserShortcut(browser_, IDC_FOCUS_SEARCH)) {
      return content::KeyboardEventProcessingResult::HANDLED;
    }
  }
  // ZAN_WAVE9_MEMBER_LAYOUT_V2
  LayoutSuperclass<views::View>(this);
  registrar_.Add(
      prefs::kFullscreenAllowed,
      base::BindRepeating(&BrowserView::UpdateFullscreenAllowedFromPolicy,
                          base::Unretained(this), CanFullscreen()));
  UpdateFullscreenAllowedFromPolicy(CanFullscreen());

bool BrowserView::CanResize() const {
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
}

bool BrowserView::ShouldDescendIntoChildForEventHandling(
    gfx::NativeView child,
    const gfx::Point& location) {
  if (organizer_tray_ && organizer_tray_->GetVisible()) {
    const gfx::Point point_in_tray_coords = views::View::ConvertPointToTarget(
        GetWidget()->GetRootView(), organizer_tray_, location);
    if (organizer_tray_->HitTestPoint(point_in_tray_coords) &&
        organizer_tray_->IsPositionInWindowCaption(point_in_tray_coords)) {
      return false;
    }
  }

  return true;
}

void BrowserView::LoadAccelerators() {
  for (const auto& entry : accelerator_list) {
    // Also register with the focus manager.
    focus_manager->RegisterAccelerator(
        accelerator, ui::AcceleratorManager::kNormalPriority, this);
  }
}

bool BrowserView::AcceleratorPressed(const ui::Accelerator& accelerator) {
  int command_id;
  // Though AcceleratorManager should not send unknown |accelerator| to us, it's
  // still possible the command cannot be executed now.
  if (!FindCommandIdForAccelerator(accelerator, &command_id)) {
    return false;
  }
  return true;
}
`,
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_EMPTY_TAB_HIDE_CONTENT_V4\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": "// ZAN_COMPACT_TOPBAR_WIN_V9\n",
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V3\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
  };

  const v4WarmVts = preUnit0Vts.replace(
    "void VerticalTabStripRegionView::HandleMouseExited() {\n  UpdateExpandOnHoverState(false);\n}",
    `void VerticalTabStripRegionView::HandleMouseExited() {
  if (zan::IsShellEnabled() && is_expanded_on_hover_ &&
      GetBoundsInScreen().Contains(
          display::Screen::Get()->GetCursorScreenPoint())) {
    return;
  }
  UpdateExpandOnHoverState(false);
}`
  );

  const results = [];
  for (const [vts, frameGn] of [
    [coldVts, M159_FRAME_BUILD_GN],
    [preUnit0Vts, preUnit0FrameGn],
    [v4WarmVts, preUnit0FrameGn],
  ]) {
    const dir = createFixtureTree({
      ...commonStubs,
      "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc": vts,
      "chrome/browser/ui/views/frame/BUILD.gn": frameGn,
    });
    try {
      runApply(dir);
      const outVts = fs.readFileSync(
        path.join(dir, "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc"),
        "utf8"
      );
      const outGn = fs.readFileSync(
        path.join(dir, "chrome/browser/ui/views/frame/BUILD.gn"),
        "utf8"
      );
      const browserView = fs.readFileSync(
        path.join(dir, "chrome/browser/ui/views/frame/browser_view.cc"), "utf8"
      );
      for (const capability of ["CanResize", "CanFullscreen", "CanMaximize"]) {
        const body = browserView.split(`bool BrowserView::${capability}() const {`)[1]?.split("}")[0];
        assert.ok(body?.includes(`!zan::IsMemberBrowser(browser_) && WidgetDelegate::${capability}()`),
          `generated BrowserView::${capability} must suppress attached-member controls`);
        assert.ok(body.includes("GetWebApiWindowResizable().value_or(true)"));
      }
      assert.match(browserView, /base::Unretained\(this\),\s*WidgetDelegate::CanFullscreen\(\)\)\);/);
      assert.ok(browserView.includes("UpdateFullscreenAllowedFromPolicy(WidgetDelegate::CanFullscreen());"));
      assert.ok(outVts.includes("ZAN_VTS_MEMBER_BROWSER_V7"));
      assert.ok(outVts.includes("ZAN_VTS_HELPER_V9"));
      assert.ok(outVts.includes("ui::EventType::kMouseEntered"));
      assert.ok(outVts.includes("ui::EventType::kMouseExited"));
      assert.ok(outVts.includes("zan::IsLeadingEdgeExitReveal("));
      assert.ok(outVts.includes("zan::kZanLeftEdgeHoverDwellMs"));
      assert.ok(outVts.includes("kZanExpandOnHoverShadowElevation = 12;"));
  assert.ok(outVts.includes("kExpandOnHoverShadowElevation = 4;"));
      assert.ok(outVts.includes("zan::ComputeSidebarShellLayout("));
      // The strip grip is the ResizeArea's only laid-out child, so it follows the area's bounds
      // and visibility in every state the area already has.
      assert.ok(outVts.includes(
        "  resize_area_ = AddChildView(std::make_unique<ZanSidebarResizeArea>(this));\n" +
        "  if (zan::IsShellEnabled()) {\n" +
        "    resize_area_->SetLayoutManager(std::make_unique<views::FillLayout>());\n" +
        "    resize_area_->AddChildView(std::make_unique<zan::SidebarResizeGrip>(\n" +
        "        zan::SidebarResizeGrip::Role::kStrip,"));
      for (const once of ["zan_sidebar_resize_grip.h", "ui/views/layout/fill_layout.h", "SidebarResizeGrip::Role::kStrip"]) {
        assert.strictEqual(outVts.split(once).length - 1, 1, once);
      }
      // Toggle Sidebar leaves upstream's collapse-button hover latch alone; only
      // the leading-edge reveal bypasses and releases it (with its one VLOG),
      // and the shell layout is told when an open flyout is being docked.
      const requestCollapse = outVts.split("void VerticalTabStripRegionView::RequestCollapse(bool collapse) {")[1]
        .split("void VerticalTabStripRegionView::AnimateExpandOnHover")[0];
      assert.ok(requestCollapse.includes("suppress_expand_on_hover_ = IsCollapseButtonHovered();"));
      assert.ok(requestCollapse.includes("it->second->ResetHoverTimers();"));
      assert.strictEqual(requestCollapse.split("suppress_expand_on_hover_ = false;").length - 1, 1);
      assert.ok(!outVts.includes("self->suppress_expand_on_hover_ ||"));
      assert.match(
        outVts,
        /self->suppress_expand_on_hover_ = false;\n\s+self->AnimateExpandOnHover\(\/\*expand=\*\/true\);/
      );
      assert.strictEqual(outVts.split("VLOG(").length - 1, 1);
      assert.ok(outVts.includes('#include "base/logging.h"'));
      assert.ok(outVts.includes("TabStripAnimations::kTabStripHoverWidth)\n                .value_or(0.0) > 0.0;"));
      assert.ok(outVts.includes("floating_geometry ? zan_shell->GetFlyoutWindowInset() : 0);"));
      assert.ok(outVts.includes("card_rect.height(), r.y(), r.height(), win_rect.x(), win_rect.width(),"));
      assert.ok(outVts.includes("zan_shell->SetFlyoutLayoutActive("));
      assert.ok(outVts.includes("zan_shell->SetFlyoutLayoutActive(false, shadow_frame());"));
      assert.ok(browserView.includes("ZAN_WAVE9_MEMBER_LAYOUT_V7"));
      assert.ok(browserView.includes("ZAN_WIN_TOGGLE_SIDEBAR_PREHANDLE_V2"));
      assert.ok(browserView.includes("ZAN_WIN_TOGGLE_SIDEBAR_ACCEL_V3"));
      assert.ok(browserView.includes("IDC_COPY_URL"));
      assert.ok(browserView.includes("IDC_TOGGLE_VERTICAL_TABS"));
      assert.ok(browserView.includes("ui::Accelerator(ui::VKEY_OEM_COMMA, ui::EF_CONTROL_DOWN)"));
      assert.ok(browserView.includes("IDC_OPTIONS"));
      const accelBody = browserView.split("bool BrowserView::AcceleratorPressed(")[1];
      const repeatIdx = accelBody.indexOf("accelerator.IsRepeat()");
      const findIdx = accelBody.indexOf("FindCommandIdForAccelerator(");
      assert.ok(repeatIdx >= 0 && findIdx >= 0 && repeatIdx < findIdx,
        "repeat swallow MUST exist and run before FindCommandIdForAccelerator rejects non-repeatable commands");
      assert.ok(browserView.includes("zan_shell->flyout_layout_active()"));
      assert.ok(browserView.includes("vertical_tab_strip_region_view_->shadow_frame());"));
      const exitFnStart = outVts.indexOf("void VerticalTabStripRegionView::HandleMouseExited() {");
      assert.ok(exitFnStart >= 0, "HandleMouseExited must exist");
      const exitFnEnd = outVts.indexOf("\n}", exitFnStart);
      const exitBody = outVts.slice(exitFnStart, exitFnEnd + 2);
      const guardCount = (exitBody.match(/IsCursorInKeepAliveZone\(/g) || []).length;
      assert.strictEqual(guardCount, 1, `HandleMouseExited must contain exactly 1 keep-alive guard, got ${guardCount}`);
      assert.ok(outVts.includes("bool VerticalTabStripRegionView::ShouldShowResizeArea() const {\n  if (zan::IsShellEnabled() &&"));
      assert.ok(outVts.includes("it->second->Start(vts->GetWidget()->GetNativeWindow());"));
      assert.ok(outVts.includes("browser_view->browser(), state_controller_, set_user_width"));
      for (const [, name, parent] of outVts.matchAll(/class (Zan\w+) : public views::(\w+)\s*\{/g)) {
        assert.ok(outVts.includes(`METADATA_HEADER(${name}, views::${parent})`), name);
        assert.ok(outVts.includes(`BEGIN_METADATA(${name})\nEND_METADATA`), name);
      }
      assert.ok(outVts.includes("!zan::IsMemberBrowser(browser_view->browser())"));
      assert.ok(outVts.includes("zan::RegisterMemberShellPromoter("));
      assert.ok(outVts.includes("resize_area_->SetVisible(false);"));
      assert.ok(outGn.includes("ZAN_FRAME_DEPS_V6"));
      assert.ok(outGn.includes('source_set("browser_view") {\n  sources = [ "browser_view.cc" ]\n  public_deps = [ ":browser_view_header" ]\n  deps = [\n    ":custom_corners_background",\n    "//chrome/browser/ui/zan",'));
      assert.ok(outGn.includes('"//chrome/browser/ui/zan:zan_inset_corners"'));
      assert.ok(outGn.includes("ZAN_FRAME_WIN_DEPS_V2"));
      assert.ok(browserView.includes("ZAN_WAVE9_MEMBER_LAYOUT_V7"));
      assert.ok(browserView.includes("zan::kZanCompactHeaderViewId"));
      results.push({ outVts, outGn });

      const log2 = runApply(dir);
      assert.ok(log2.includes("already patched: chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc"));
      assert.ok(log2.includes("already patched: chrome/browser/ui/views/frame/BUILD.gn"));
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  }
  assert.strictEqual(results[1].outVts, results[0].outVts, "VTS pre-unit0 upgrade must be byte-identical to cold patch");
  assert.strictEqual(results[2].outVts, results[0].outVts, "VTS V4 warm upgrade must be byte-identical to cold patch");
  assert.strictEqual(results[1].outGn, results[0].outGn, "frame/BUILD.gn upgrade must be byte-identical to cold patch");
});

test("apply-patches.mjs browser_command_controller V2 intercepts ExecuteCommandWithDispositionAndContext identically across cold and V1 states", () => {
  const coldBcc = `#include "chrome/browser/ui/browser_command_controller.h"

bool BrowserCommandController::ExecuteCommandWithDispositionAndContext(
    int id,
    ui::mojom::WindowOpenDisposition disposition,
    std::optional<actions::ActionInvocationContext> context,
    base::TimeTicks time_stamp) {
  DCHECK(IsCommandEnabled(id)) << "Invalid/disabled command " << id;

  return command_updater_->ExecuteCommandWithDisposition(
      id, disposition, std::move(context), time_stamp);
}

void BrowserCommandController::HandleCommandWithDisposition(
    int id,
    ui::mojom::WindowOpenDisposition disposition,
    base::TimeTicks time_stamp) {
  DCHECK(IsCommandEnabled(id)) << "Invalid/disabled command " << id;
}
`;

  const v1Bcc = `#include "chrome/browser/ui/browser_command_controller.h"
#include "chrome/browser/ui/zan/zan_hooks.h"

bool BrowserCommandController::ExecuteCommandWithDispositionAndContext(
    int id,
    ui::mojom::WindowOpenDisposition disposition,
    std::optional<actions::ActionInvocationContext> context,
    base::TimeTicks time_stamp) {
  DCHECK(IsCommandEnabled(id)) << "Invalid/disabled command " << id;

  return command_updater_->ExecuteCommandWithDisposition(
      id, disposition, std::move(context), time_stamp);
}

void BrowserCommandController::HandleCommandWithDisposition(
    int id,
    ui::mojom::WindowOpenDisposition disposition,
    base::TimeTicks time_stamp) {
  DCHECK(IsCommandEnabled(id)) << "Invalid/disabled command " << id;
  if (zan::TryHandleBrowserShortcut(browser_, id)) {
    return;
  }
}
`;

  const commonStubs = {
    ...ALREADY_PATCHED_STUBS,
    "chrome/browser/ui/views/frame/BUILD.gn": "# ZAN_FRAME_DEPS_V6\n",
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_EMPTY_TAB_HIDE_CONTENT_V4\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": "// ZAN_COMPACT_TOPBAR_WIN_V9\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V3\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
  };

  const outputs = [];
  for (const input of [coldBcc, v1Bcc]) {
    const dir = createFixtureTree({
      ...commonStubs,
      "chrome/browser/ui/browser_command_controller.cc": input,
    });
    try {
      runApply(dir);
      const out = fs.readFileSync(
        path.join(dir, "chrome/browser/ui/browser_command_controller.cc"),
        "utf8"
      );
      assert.ok(out.includes("ZAN_SHORTCUT_INTERCEPT_V2"));
      assert.ok(out.includes("if (zan::TryHandleBrowserShortcut(browser_, id)) {\n    return true;\n  }"));
      assert.strictEqual((out.match(/zan::TryHandleBrowserShortcut/g) || []).length, 1);
      outputs.push(out);
      const log2 = runApply(dir);
      assert.ok(log2.includes("already patched: chrome/browser/ui/browser_command_controller.cc"));
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  }
  assert.strictEqual(outputs[1], outputs[0], "V1->V2 browser_command_controller upgrade must be byte-identical to cold patch");
});

test("apply-patches.mjs cleanly upgrades a warm pre-3C-2 tree (unpatching 2 legacy WebUI hooks + pruning retired overlay files) to match a cold tree byte-for-byte", () => {
  const coldConfigs = [
    '#include "chrome/browser/ui/webui/webui_toolbar/webui_toolbar_ui.h"',
    "void RegisterChromeWebUIConfigs() {",
    "  map.AddWebUIConfig(std::make_unique<WebUIToolbarConfig>());",
    "}",
    "",
  ].join("\n");
  const warmConfigs = [
    '#include "chrome/browser/ui/webui/webui_toolbar/webui_toolbar_ui.h"',
    '#include "chrome/browser/ui/zan/zan_shell_ui.h"',
    "void RegisterChromeWebUIConfigs() {",
    "  map.AddWebUIConfig(std::make_unique<WebUIToolbarConfig>());",
    "  map.AddWebUIConfig(std::make_unique<zan::ZanShellUIConfig>());",
    "}",
    "",
  ].join("\n");
  const coldWebuiGn = [
    'source_set("webui") {',
    "  deps = [",
    '    "//chrome/browser/glic",',
    '    "//chrome/browser/ui/webui/about",',
    "  ]",
    "}",
    "",
  ].join("\n");
  const warmWebuiGn = [
    'source_set("webui") {',
    "  deps = [",
    '    "//chrome/browser/glic",',
    '    "//chrome/browser/ui/webui/about",',
    '    "//chrome/browser/ui/zan",',
    "  ]",
    "}",
    "",
  ].join("\n");

  const commonStubs = {
    ...ALREADY_PATCHED_STUBS,
    "chrome/browser/ui/views/frame/BUILD.gn": "# ZAN_FRAME_DEPS_V6\n",
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_EMPTY_TAB_HIDE_CONTENT_V4\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": "// ZAN_COMPACT_TOPBAR_WIN_V9\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V3\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
  };

  const coldDir = createFixtureTree({
    ...commonStubs,
    "chrome/browser/ui/webui/chrome_web_ui_configs.cc": coldConfigs,
    "chrome/browser/ui/webui/BUILD.gn": coldWebuiGn,
  });
  const warmDir = createFixtureTree({
    ...commonStubs,
    "chrome/browser/ui/webui/chrome_web_ui_configs.cc": warmConfigs,
    "chrome/browser/ui/webui/BUILD.gn": warmWebuiGn,
    "chrome/browser/ui/zan/zan_shell_ui.cc": "// stale legacy WebUI file\n",
    "chrome/browser/ui/zan/zan_host_handler.cc": "// stale legacy WebUI file\n",
    "chrome/browser/ui/zan/zan_shell_data_source.cc": "// stale legacy WebUI file\n",
    "chrome/browser/ui/zan/local-wip/notes.cc": "// maintainer local WIP file must survive\n",
    "chrome/browser/ui/zan/scratch_probe.cc": "// maintainer local file must survive\n",
  });
  try {
    runApply(coldDir);
    const warmLog = runApply(warmDir);
    assert.ok(warmLog.includes("unpatched legacy WebUI: chrome/browser/ui/webui/chrome_web_ui_configs.cc"));
    assert.ok(warmLog.includes("unpatched legacy WebUI: chrome/browser/ui/webui/BUILD.gn"));
    assert.ok(warmLog.includes("pruned retired overlay: chrome/browser/ui/zan/zan_shell_ui.cc"));

    assert.strictEqual(
      fs.readFileSync(path.join(warmDir, "chrome/browser/ui/webui/chrome_web_ui_configs.cc"), "utf8"),
      fs.readFileSync(path.join(coldDir, "chrome/browser/ui/webui/chrome_web_ui_configs.cc"), "utf8"),
    );
    assert.strictEqual(
      fs.readFileSync(path.join(warmDir, "chrome/browser/ui/webui/BUILD.gn"), "utf8"),
      fs.readFileSync(path.join(coldDir, "chrome/browser/ui/webui/BUILD.gn"), "utf8"),
    );
    // Maintainer local files/dirs MUST survive while all retired WebUI files are pruned.
    assert.strictEqual(
      fs.readFileSync(path.join(warmDir, "chrome/browser/ui/zan/local-wip/notes.cc"), "utf8"),
      "// maintainer local WIP file must survive\n",
    );
    assert.strictEqual(
      fs.readFileSync(path.join(warmDir, "chrome/browser/ui/zan/scratch_probe.cc"), "utf8"),
      "// maintainer local file must survive\n",
    );
    assert.strictEqual(fs.existsSync(path.join(warmDir, "chrome/browser/ui/zan/zan_shell_ui.cc")), false);
    assert.strictEqual(fs.existsSync(path.join(warmDir, "chrome/browser/ui/zan/zan_host_handler.cc")), false);
    assert.strictEqual(fs.existsSync(path.join(warmDir, "chrome/browser/ui/zan/zan_shell_data_source.cc")), false);
    const coldZanFiles = fs.readdirSync(path.join(coldDir, "chrome/browser/ui/zan")).sort();
    const warmZanFiles = fs
      .readdirSync(path.join(warmDir, "chrome/browser/ui/zan"))
      .filter((n) => n !== "local-wip" && n !== "scratch_probe.cc")
      .sort();
    assert.deepStrictEqual(warmZanFiles, coldZanFiles, "Warm tree overlay file set must match cold tree exactly");

    // Second run must be a clean no-op (zero re-unpatch or re-prune).
    const warmLog2 = runApply(warmDir);
    assert.ok(!warmLog2.includes("unpatched legacy WebUI:"));
    assert.ok(!warmLog2.includes("pruned retired overlay:"));
  } finally {
    fs.rmSync(coldDir, { recursive: true, force: true });
    fs.rmSync(warmDir, { recursive: true, force: true });
  }
});

test("unpatchLegacyWebUi surfaces non-ENOENT unlink errors instead of silently ignoring them", () => {
  if (process.platform === "win32" || (typeof process.getuid === "function" && process.getuid() === 0)) {
    return;
  }
  const commonStubs = {
    ...ALREADY_PATCHED_STUBS,
    "chrome/browser/ui/views/frame/BUILD.gn": "# ZAN_FRAME_DEPS_V6\n",
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_EMPTY_TAB_HIDE_CONTENT_V4\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": "// ZAN_COMPACT_TOPBAR_WIN_V9\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V3\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
  };
  const dir = createFixtureTree(commonStubs);
  const zanDir = path.join(dir, "chrome/browser/ui/zan");
  try {
    // First populate current overlay files so copyTree is a no-op on the second run.
    runApply(dir);
    fs.writeFileSync(path.join(zanDir, "zan_shell_ui.cc"), "// retired\n", "utf8");
    fs.chmodSync(zanDir, 0o555);
    assert.throws(
      () => runApply(dir),
      /EACCES|EPERM/,
      "apply-patches.mjs must fail loudly when a retired overlay file cannot be removed",
    );
  } finally {
    try {
      fs.chmodSync(zanDir, 0o755);
    } catch {}
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("R01 warm-tree integrity: apply-patches.mjs fails loudly on same-marker body or transform drift", () => {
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

    // 1. Mutate patched file body while keeping the exact same marker (Astra R01 probe).
    const target = path.join(dir, "chrome/browser/ui/tabs/tab_strip_prefs.cc");
    const orig = fs.readFileSync(target, "utf8");
    fs.writeFileSync(
      target,
      "registry->RegisterBooleanPref(prefs::kVerticalTabsEnabled, false);  // ZAN_DEFAULT_VERTICAL_TABS\n",
      "utf8",
    );
    assert.throws(
      () => runApply(dir),
      /chrome\/browser\/ui\/tabs\/tab_strip_prefs\.cc: Warm-tree patch content drift/,
      "apply-patches.mjs must fail loudly instead of silently reporting already patched on same-marker content drift",
    );

    // 2. Restore original file and simulate apply-patches.mjs script drift under the same marker.
    fs.writeFileSync(target, orig, "utf8");
    const statePath = path.join(dir, ".zan-patch-state.json");
    const st = JSON.parse(fs.readFileSync(statePath, "utf8"));
    st["chrome/browser/ui/tabs/tab_strip_prefs.cc"].scriptHash = "0".repeat(64);
    fs.writeFileSync(statePath, JSON.stringify(st, null, 2), "utf8");
    assert.throws(
      () => runApply(dir),
      /chrome\/browser\/ui\/tabs\/tab_strip_prefs\.cc: Warm-tree patch script drift/,
      "apply-patches.mjs must fail loudly when apply-patches.mjs changed under a reused marker",
    );

    // 3. R3/R4 single-shot preflight: missing 3 trusted digests lists ALL 3 files in ONE
    //    `git checkout -- ...` command without modifying ANY file (including overlay or retired files).
    const overlayProbe = path.join(dir, "chrome/browser/ui/zan/zan_hooks.h");
    const retiredProbe = path.join(dir, "chrome/browser/ui/zan/zan_shell_ui.h");
    const sentinel = "previous snapshot bytes\n";
    fs.writeFileSync(overlayProbe, sentinel, "utf8");
    fs.writeFileSync(retiredProbe, sentinel, "utf8");
    delete st["chrome/browser/ui/tabs/tab_strip_prefs.cc"];
    delete st["chrome/browser/ui/startup/BUILD.gn"];
    delete st["chrome/browser/ui/startup/infobar_utils.cc"];
    fs.writeFileSync(statePath, JSON.stringify(st, null, 2), "utf8");
    let preflightErr = null;
    try {
      runApply(dir);
    } catch (err) {
      preflightErr = String(err.stderr || err.message);
    }
    assert.ok(preflightErr, "expected preflight error for 3 missing trusted digests");
    assert.match(preflightErr, /preflight failed for 3 file\(s\) \(no files modified\)/);
    assert.match(
      preflightErr,
      /git checkout -- chrome\/browser\/ui\/tabs\/tab_strip_prefs\.cc chrome\/browser\/ui\/startup\/BUILD\.gn chrome\/browser\/ui\/startup\/infobar_utils\.cc/,
    );
    assert.equal(fs.readFileSync(overlayProbe, "utf8"), sentinel, "preflight failure must not overwrite overlay files");
    assert.equal(fs.existsSync(retiredProbe), true, "preflight failure must not delete retired WebUI files");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

for (const stateCase of ["legacy", "truncated"]) {
  test("R2 migration verifies previous warm bytes: " + stateCase, () => {
    const dir = createFixtureTree({
      "chrome/browser/ui/views/frame/BUILD.gn": M159_FRAME_BUILD_GN,
      "chrome/browser/ui/views/frame/multi_contents_view.cc": M159_MULTI_CONTENTS_VIEW_CC,
      "chrome/browser/ui/views/frame/browser_frame_view_win.cc": M159_WIN_FRAME_V1,
      "chrome/app/chrome_main_delegate.cc": M159_CHROME_MAIN_DELEGATE_CC,
      "chrome/app/chrome_exe_main_mac.c": M159_CHROME_EXE_MAIN_MAC_C,
      "components/os_crypt/common/keychain_password_mac.mm": M159_KEYCHAIN_PASSWORD_MAC_MM,
    });
    try {
      const rel = "chrome/browser/ui/tabs/tab_strip_prefs.cc";
      const correct = "registry->RegisterBooleanPref(prefs::kVerticalTabsEnabled, true);  // ZAN_DEFAULT_VERTICAL_TABS";
      fs.writeFileSync(path.join(dir, rel), correct.replace("true", "false"));
      if (stateCase === "legacy") {
        fs.rmSync(path.join(dir, ".zan-patch-state.json"), { force: true });
      } else {
        fs.writeFileSync(path.join(dir, ".zan-patch-state.json"), "{");
      }
      assert.throws(
        () => runApply(dir),
        /Unverified warm-tree patch state|Corrupt warm-tree patch state/i,
        "apply-patches.mjs must refuse unverified legacy or truncated warm-tree patch state",
      );
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  });
}

test("multi_contents_view.cc warm V2 -> V4 upgrade matches cold patch byte-for-byte", () => {
  const v2WarmMcv = `
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include <map>
#include <utility>
#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_solid_color.h"

namespace {
std::map<MultiContentsView*,
         std::pair<const BrowserWindowInterface*, uint64_t>>&
ZanMcvFrameColorSubs() {
  static base::NoDestructor<std::map<
      MultiContentsView*, std::pair<const BrowserWindowInterface*, uint64_t>>>
      subs;
  return *subs;
}

void UnregisterZanMcvFrameColorSub(MultiContentsView* view) {
  auto& subs = ZanMcvFrameColorSubs();
  if (auto it = subs.find(view); it != subs.end()) {
    zan::UnregisterFrameColorChangedCallback(it->second.first,
                                             it->second.second);
    subs.erase(it);
  }
}

void ApplyZanFrameColorToBackground(views::View* bg_view,
                                    BrowserView* browser_view) {
  if (!zan::IsShellEnabled() || !browser_view || !bg_view ||
      !bg_view->layer() || !bg_view->layer()->AsSolidColor()) {
    return;
  }
  if (auto argb = zan::GetFrameColorForBrowser(browser_view->browser())) {
    bg_view->layer()->AsSolidColor()->SetColor(
        SkColor4f::FromColor(static_cast<SkColor>(*argb)));
  }
}
}  // namespace

MultiContentsView::MultiContentsView(BrowserView* browser_view) {
  background_view_ =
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
  }
  auto lens_overlay_view = std::make_unique<views::View>();
  lens_overlay_view_ = AddChildView(std::move(lens_overlay_view));
}

MultiContentsView::~MultiContentsView() {
  UnregisterZanMcvFrameColorSub(this);
  background_view_ = nullptr;
}

void MultiContentsView::OnThemeChanged() {
  views::View::OnThemeChanged();
  ApplyZanFrameColorToBackground(background_view_, browser_view_);
  UpdateContentsBorderAndOverlay();
}

const gfx::RoundedCornersF& MultiContentsView::GetBackgroundRadii() const {
  return background_view_->GetRoundedCorners();
}

void MultiContentsView::SetBackgroundRadii(const gfx::RoundedCornersF& radii) {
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
}

views::ProposedLayout MultiContentsView::CalculateProposedLayout(
    const views::SizeBounds& size_bounds) const {
  gfx::Rect available_space = gfx::Rect(width, height);
  // ZAN_ARC_INSET_FRAME_V2: Arc-style frame inset & rounded web contents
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
  }
  layouts.child_layouts.emplace_back(lens_overlay_view_.get(),
                                     lens_overlay_view_->GetVisible(),
                                     gfx::Rect(width, height));
  return layouts;
}

void MultiContentsView::SetTargetContentBounds(
    std::optional<TargetContentBounds> target_content_bounds) {
  if (target_content_bounds_ == target_content_bounds) {
    return;
  }
  target_content_bounds_ = target_content_bounds;
}

void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {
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
  ApplyZanFrameColorToBackground(background_view_, browser_view_);
  if (!target_content_bounds_) {
    return;
  }
  if (!IsInSplitView()) {
    const auto outsets = -target_content_bounds_->clipped_area.ToOutsets();
    GetActiveContentsContainerView()->SetTargetContentBounds(outsets);
    GetInactiveContentsContainerView()->SetTargetContentBounds(std::nullopt);
    return;
  }
}

void MultiContentsView::UpdateContentsBorderAndOverlay() {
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
}
`;

  const outPair = [];
  for (const mcvSrc of [M159_MULTI_CONTENTS_VIEW_CC, v2WarmMcv]) {
    const dir = createFixtureTree({
      "chrome/browser/ui/views/frame/BUILD.gn": M159_FRAME_BUILD_GN,
      "chrome/browser/ui/views/frame/multi_contents_view.cc": mcvSrc,
      "chrome/browser/ui/views/frame/browser_frame_view_win.cc": M159_WIN_FRAME_V1,
      "chrome/app/chrome_main_delegate.cc": M159_CHROME_MAIN_DELEGATE_CC,
      "chrome/app/chrome_exe_main_mac.c": M159_CHROME_EXE_MAIN_MAC_C,
      "components/os_crypt/common/keychain_password_mac.mm": M159_KEYCHAIN_PASSWORD_MAC_MM,
    });
    try {
      runApply(dir);
      const patched = fs.readFileSync(
        path.join(dir, "chrome/browser/ui/views/frame/multi_contents_view.cc"),
        "utf8"
      );
      assert.ok(patched.includes("ZAN_ARC_INSET_FRAME_V5"));
      assert.ok(patched.includes("IsZanBrowserFullscreen("));
      assert.ok(!patched.includes("!browser_view_->IsFullscreen()"));
      assert.ok(!patched.includes("ZanMcvFrameColorSubs"));
      assert.ok(patched.includes("ZanMcvStates()"));
      assert.ok(patched.includes("requested_bg_radii"));
      assert.ok(patched.includes("corner_masks->AttachToHost(this)"));
      // The gap grip is added once, above the corner pieces and below the Lens overlay, and laid
      // out in the leading frame inset of the first pane.
      const gapView = patched.indexOf("zan_state->sidebar_resize_gap =\n        AddChildView(");
      assert.ok(gapView > patched.indexOf("corner_masks->AttachToHost(this)"));
      assert.ok(gapView < patched.indexOf("lens_overlay_view_ = AddChildView("));
      const gapLayout = patched.indexOf("zan_state->sidebar_resize_gap.get(), zan_inset && gap > 0,");
      assert.ok(gapLayout > patched.indexOf("corner_masks->PopulateChildLayouts("));
      assert.ok(gapLayout < patched.indexOf("layouts.child_layouts.emplace_back(lens_overlay_view_.get(),"));
      assert.ok(patched.includes("gfx::Rect(start_rect.x() - gap, start_rect.y(), gap,"));
      for (const once of ["zan_sidebar_resize_grip.h", "SidebarResizeGrip::Role::kGap",
          "raw_ptr<zan::SidebarResizeGrip> sidebar_resize_gap", "zan_state->sidebar_resize_gap.get()"]) {
        assert.strictEqual(patched.split(once).length - 1, 1, once);
      }
      outPair.push(patched);
      const log2 = runApply(dir);
      assert.ok(log2.includes("already patched: chrome/browser/ui/views/frame/multi_contents_view.cc"));
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  }
  assert.strictEqual(outPair[1], outPair[0], "V2 -> V6 warm upgrade must be byte-identical to cold patch");

  // Also verify true V4 -> V6 warm upgrade (closing PR #92 P2 test-gap):
  // generate a V4-era MCV (without IsZanBrowserFullscreen, without V6 target bounds)
  // and verify warm upgrade matches cold V6 byte-for-byte.
  const v4WarmMcv = outPair[0]
    .replace("ZAN_ARC_INSET_FRAME_V5", "ZAN_ARC_INSET_FRAME_V4")
    .replace(
      /  \/\/ ZAN_EMPTY_TAB_HIDE_CONTENT_V4:[\s\S]*?state->empty_canvas->SetVisible\(false\);\n  \}\n\n/,
      ""
    )
    .replace(
      /bool IsZanBrowserFullscreen\(const BrowserView\* browser_view\) \{[\s\S]*?\n\}\n\n/,
      ""
    )
    .replaceAll("!IsZanBrowserFullscreen(browser_view)", "!browser_view->IsFullscreen()")
    .replace(
      "const bool is_fullscreen = IsZanBrowserFullscreen(browser_view);",
      "const bool is_fullscreen = browser_view && browser_view->IsFullscreen();"
    )
    .replace(
      `  if (target_content_bounds && zan::IsShellEnabled() && browser_view_) {
    const int upstream_collapsed_w =
        zan::GetVtsAnimatingCollapsedWidthForBrowser(browser_view_->browser());
    if (upstream_collapsed_w > 0) {
      const auto adj = zan::AdjustCollapsedTargetContentBounds(
          target_content_bounds->actual_size.width(),
          target_content_bounds->clipped_area.left(), browser_view_->width(),
          upstream_collapsed_w);
      target_content_bounds->actual_size.set_width(adj.actual_width);
      target_content_bounds->clipped_area.set_left(adj.clipped_left);
    }
  }\n`,
      ""
    )
    .replace(
      `    gfx::Insets effective_clip = target_content_bounds_->clipped_area;
    if (zan::IsShellEnabled()) {
      effective_clip.set_left(zan::ComputeUnclampedMcvLeadingLeft(
          target_content_bounds_->actual_size.width(), layout.host_size.width(),
          effective_clip.right()));
    }
    const auto outsets = -effective_clip.ToOutsets();`,
      "    const auto outsets = -target_content_bounds_->clipped_area.ToOutsets();"
    );
  const v4Dir = createFixtureTree({
    "chrome/browser/ui/views/frame/BUILD.gn": M159_FRAME_BUILD_GN,
    "chrome/browser/ui/views/frame/multi_contents_view.cc": v4WarmMcv,
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": M159_WIN_FRAME_V1,
    "chrome/app/chrome_main_delegate.cc": M159_CHROME_MAIN_DELEGATE_CC,
    "chrome/app/chrome_exe_main_mac.c": M159_CHROME_EXE_MAIN_MAC_C,
    "components/os_crypt/common/keychain_password_mac.mm": M159_KEYCHAIN_PASSWORD_MAC_MM,
  });
  try {
    runApply(v4Dir);
    const v4Upgraded = fs.readFileSync(
      path.join(v4Dir, "chrome/browser/ui/views/frame/multi_contents_view.cc"),
      "utf8"
    );
    assert.strictEqual(v4Upgraded, outPair[0], "True V4 -> V6 warm upgrade must be byte-identical to cold patch");
  } finally {
    fs.rmSync(v4Dir, { recursive: true, force: true });
  }
});

test("multi_contents_view.cc M160 BeforeApplyLayout preserves UpdateTopSeparatorLayer and is 2x idempotent", () => {
  const m160Mcv = M159_MULTI_CONTENTS_VIEW_CC.replace(
    "void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {\n  if (!target_content_bounds_) {",
    "void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {\n  UpdateTopSeparatorLayer(layout);\n\n  if (!target_content_bounds_) {"
  );
  assert.notStrictEqual(m160Mcv, M159_MULTI_CONTENTS_VIEW_CC);
  const dir = createFixtureTree({
    "chrome/browser/ui/views/frame/BUILD.gn": M159_FRAME_BUILD_GN,
    "chrome/browser/ui/views/frame/multi_contents_view.cc": m160Mcv,
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": M159_WIN_FRAME_V1,
    "chrome/app/chrome_main_delegate.cc": M159_CHROME_MAIN_DELEGATE_CC,
    "chrome/app/chrome_exe_main_mac.c": M159_CHROME_EXE_MAIN_MAC_C,
    "components/os_crypt/common/keychain_password_mac.mm": M159_KEYCHAIN_PASSWORD_MAC_MM,
  });
  try {
    runApply(dir);
    const pass1 = fs.readFileSync(
      path.join(dir, "chrome/browser/ui/views/frame/multi_contents_view.cc"),
      "utf8"
    );
    assert.ok(pass1.includes("ZAN_ARC_INSET_FRAME_V5"));
    assert.ok(
      pass1.includes(
        "void MultiContentsView::BeforeApplyLayout(const views::ProposedLayout& layout) {\n  UpdateTopSeparatorLayer(layout);\n\n  const bool is_in_split = IsInSplitView();"
      ),
      "M160 BeforeApplyLayout must preserve UpdateTopSeparatorLayer(layout) before Zan inset visuals"
    );
    const log2 = runApply(dir);
    assert.ok(log2.includes("already patched: chrome/browser/ui/views/frame/multi_contents_view.cc"));
    const pass2 = fs.readFileSync(
      path.join(dir, "chrome/browser/ui/views/frame/multi_contents_view.cc"),
      "utf8"
    );
    assert.strictEqual(pass2, pass1);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("Windows ships one renderer: win.gn turns off the separate chrome_renderer.dll", () => {
  const gnDir = path.join(scriptDir, "..", "gn");
  assert.match(fs.readFileSync(path.join(gnDir, "win.gn"), "utf8"), /^enable_separate_renderer_binary = false$/m);
  // The argument only exists for Windows targets' packaging; macOS and the shared args leave it alone.
  for (const f of ["mac.gn", "common.gn"]) {
    assert.ok(!fs.readFileSync(path.join(gnDir, f), "utf8").includes("enable_separate_renderer_binary"));
  }
});

test("macOS framework is stripped: mac.gn turns stripping on for the non-official build", () => {
  const gnDir = path.join(scriptDir, "..", "gn");
  assert.match(fs.readFileSync(path.join(gnDir, "mac.gn"), "utf8"), /^enable_stripping = true$/m);
  assert.match(fs.readFileSync(path.join(gnDir, "common.gn"), "utf8"), /^is_official_build = false$/m);
});

test("Windows branding overlay: win.gn selects a placeholder-free Zan BRANDING and chromium.ico is the Zan icon", () => {
  const engineDir = path.join(scriptDir, "..");
  const winGn = fs.readFileSync(path.join(engineDir, "gn/win.gn"), "utf8");
  const brandingRel = winGn.match(/^branding_file_path = "\/\/([^"]+)"$/m)?.[1];
  assert.ok(brandingRel, "win.gn must set branding_file_path");
  // macOS keeps upstream branding: its bundle, framework and helper names derive from PRODUCT_FULLNAME.
  assert.ok(!fs.readFileSync(path.join(engineDir, "gn/mac.gn"), "utf8").includes("branding_file_path"));
  assert.ok(!fs.readFileSync(path.join(engineDir, "gn/common.gn"), "utf8").includes("branding_file_path"));

  const branding = Object.fromEntries(
    fs.readFileSync(path.join(engineDir, "overlay", brandingRel), "utf8").trimEnd().split("\n").map((l) => l.split(/=(.*)/s).slice(0, 2)),
  );
  // Same key set as upstream chrome/app/theme/chromium/BRANDING (templates substitute every key).
  assert.deepEqual(Object.keys(branding), [
    "COMPANY_FULLNAME", "COMPANY_SHORTNAME", "PRODUCT_FULLNAME", "PRODUCT_SHORTNAME",
    "PRODUCT_INSTALLER_FULLNAME", "PRODUCT_INSTALLER_SHORTNAME", "COPYRIGHT",
    "MAC_BUNDLE_ID", "MAC_CREATOR_CODE", "MAC_TEAM_ID",
  ]);
  assert.equal(branding.PRODUCT_FULLNAME, "Zan");
  assert.equal(branding.PRODUCT_SHORTNAME, "Zan");
  assert.equal(branding.COMPANY_FULLNAME, "AFK-surf");
  // Non-official builds read LASTCHANGE.dummy, which defines no LASTCHANGE_YEAR: upstream's
  // "Copyright @LASTCHANGE_YEAR@ ..." shipped verbatim in chrome.exe. No placeholders allowed.
  for (const [k, v] of Object.entries(branding)) {
    assert.ok(!v.includes("@"), `${k} must not contain an unsubstituted @PLACEHOLDER@: ${v}`);
  }
  assert.ok(branding.COPYRIGHT.includes("The Chromium Authors"));

  // chrome_exe.rc / chrome_dll.rc embed theme\chromium\win\chromium.ico as IDR_MAINFRAME (exe, window and taskbar icon).
  assert.ok(
    fs.readFileSync(path.join(engineDir, "overlay/chrome/app/theme/chromium/win/chromium.ico"))
      .equals(fs.readFileSync(path.join(scriptDir, "../../scripts/release/zan.ico"))),
    "engine chromium.ico overlay must stay byte-identical to scripts/release/zan.ico",
  );
});

// Upstream lines the Route D member restore edits of session_restore.cc anchor on.
const MEMBER_RESTORE_ANCHORS = `    active_restorers.insert(this);
  void OnBrowserClosed(BrowserWindowInterface* browser) override {
    if (browser == browser_) {
      if (log_event_) {
        LogSessionServiceRestoreCanceledEvent(profile_);
      }
      delete this;
    }
  }
  Profile* profile() { return profile_; }
      return;
    }

    ProcessSessionWindowsAndNotify(&windows_, active_window_id_);
  }
      if (is_first_window && is_normal_window &&
          ShouldRestoreToExistingBrowser()) {
      bool close_active_tab = clobber_existing_tab_ && is_first_window &&
                              is_normal_window && active_tab &&
                              browser == browser_ && !window->tabs.empty();
  raw_ptr<BrowserWindowInterface, DanglingUntriaged> browser_;
`;

test("session journal rebuild and restore cover native window and per-tab extra data", () => {
  const save = "chrome/browser/sessions/session_service_base.cc";
  const load = "chrome/browser/sessions/session_restore.cc";
  const dir = createFixtureTree({
    "chrome/browser/ui/browser_tabrestore.cc": '#include "chrome/browser/ui/browser_tabrestore.h"\n' +
        '  glic::RestoreGlicStateFromExtraData(web_contents.get(), extra_data);\n',
    [save]: '#include "chrome/browser/sessions/session_service_base.h"\n' +
        '      sessions::CreateSetTabWindowCommand(window_id, session_id));\n' +
        '  windows_to_track->insert(browser->GetSessionID());\n',
    [load]: '#include "chrome/browser/sessions/session_restore.h"\n' +
        '    WebContents* web_contents;\n    if (disposition ==\n' +
        'tab.user_agent_override, tab.extra_data,\n          true /* from_session_restore */);\n' +
        'tab.user_agent_override, tab.extra_data,\n          true /* from_session_restore */, std::nullopt);\n' +
        '    // Apply the stored group.\n' +
        '        tab.extra_data, true /* from_session_restore */, is_active_browser);\n' +
        '      // 2. Track TYPE_NORMAL browsers.\n' +
        '      if (startup_tabs_.empty() ||\n' +
        '          (startup_tabs_.size() == 1 && whats_new::IsEnabled() &&\n' +
        '           startup_tabs_[0].url == whats_new::GetWebUIStartupURL())) {\n' +
        '        // No tab browsers were created and no URLs were supplied on the command\n' +
        '        // line, or only the What\'s New page is specified at startup and may or\n' +
        '        // may not add a tab. Open the new tab page.\n' +
        '        startup_tabs_.emplace_back(chrome::ChromeUINewTabURLAsGURL());\n' +
        '      }\n' +
        '      AppendURLsToBrowser(browser, startup_tabs_);\n' +
        '      browser->GetWindow()->Show();\n' +
        '    if (browser_to_activate) {\n      browser_to_activate->GetWindow()->Activate();\n    }\n' +
        '           !browser_->GetProfile()->IsOffTheRecord() &&\n' +
        '           browser_->GetWindow()->IsVisible();\n' +
        MEMBER_RESTORE_ANCHORS,
    "chrome/browser/ui/views/frame/BUILD.gn": "// ZAN_FRAME_DEPS_V6\n",
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_EMPTY_TAB_HIDE_CONTENT_V4\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": "// ZAN_COMPACT_TOPBAR_WIN_V9\n",
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V3\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
  });
  try {
    runApply(dir);
    const read = name => fs.readFileSync(path.join(dir, name), "utf8");
    assert.match(read(save), /CreateAddTabExtraDataCommand\(session_id, zan::kTabPlacement/);
    assert.match(read(save), /CreateAddWindowExtraDataCommand\(/);
    assert.match(read("chrome/browser/ui/browser_tabrestore.cc"),
                 /RestoreTabPlacement\(web_contents.get\(\), extra_data\);[\s\S]+RestoreGlicState/);
    assert.match(read(load), /is_foreign_session_restore_ \? foreign_extra : tab.extra_data/);
    assert.match(read(load), /RestoreWindowSpace\(browser, window->extra_data\)/);
    assert.ok(read(load).includes(
      "           (browser_->GetWindow()->IsVisible() ||\n            zan::IsHiddenLiveMemberBrowser(browser_));"));
    assert.ok(read(load).includes(
      "    if (browser_to_activate && !zan_member_restore_ &&\n        !zan::IsHiddenLiveMemberBrowser(browser_to_activate)) {\n" +
        "      browser_to_activate->GetWindow()->Activate();"));
    const restored = read(load);
    assert.ok(restored.includes('#include "chrome/browser/ui/zan/zan_member_restore.h"'));
    assert.ok(restored.includes("  bool zan_member_restore_ = false;"));
    assert.ok(restored.includes(
      "    if (zan_member_restore_ && (!ShouldRestoreToExistingBrowser() ||\n" +
        "                                !zan::IsLiveMemberBrowser(browser_))) {\n      CancelZanMemberRestore();\n      return;"),
              "a closing member cancels whether visible or hidden, through the one cancel exit");
    const cancelExit = restored.slice(restored.indexOf("  void CancelZanMemberRestore() {"));
    const stop = cancelExit.indexOf("browser_collection_observation_.Reset();");
    const invalidate = cancelExit.indexOf("weak_factory_.InvalidateWeakPtrs();");
    const notify = cancelExit.indexOf("SessionRestore::on_session_restored_callbacks()->Notify(profile_, 0);");
    const end = cancelExit.indexOf("delete this;");
    assert.ok(stop >= 0 && stop < invalidate && invalidate < notify && notify < end,
              "the cancel exit stops observing and drops pending reads before notifying, so a browser closed " +
                "inside the notification cannot re-enter (one notification, one delete)");
    assert.equal(restored.split("on_session_restored_callbacks()->Notify(profile_, 0)").length - 1, 1,
                 "only the cancel exit notifies a cancelled member restore");
    assert.ok(restored.includes("return window->window_id == active_window_id_ ? 0 : 1;"),
              "the last active normal window leads the merge");
    assert.ok(restored.includes(
      "      if (zan_member_restore_ &&\n          (!is_normal_window || !ShouldRestoreToExistingBrowser() ||\n" +
        "           !zan::IsLiveMemberBrowser(browser_))) {\n        continue;"),
              "a member restore never creates a window, and stops filling a member that started closing");
    assert.ok(restored.includes(
      "    active_restorers.insert(this);\n    zan_member_restore_ = zan::IsMemberRestorePending(browser_);"),
              "the restorer itself remembers it is a member restore, from construction");
    assert.ok(restored.includes(
      "      if (zan_member_restore_) {\n        CancelZanMemberRestore();\n        return;\n      }"),
              "a member closed before its session is read still ends the restore ExitTypeService waits on");
    assert.ok(restored.includes("    if (browser_to_activate && !zan_member_restore_ &&"),
              "a member restore never activates");
    assert.ok(restored.includes("          (!zan_member_restore_ || is_first_window)) {\n        zan::RestoreWindowSpace"),
              "only the leading window sets the member's Space");
    assert.ok(restored.includes("      if ((is_first_window || zan_member_restore_) && is_normal_window &&"));
    assert.ok(restored.includes("                               zan::IsEmptyPlaceholderTab(active_tab));"),
              "a member restore only ever clobbers the invisible placeholder");
    assert.match(runApply(dir), /already patched: chrome\/browser\/sessions\/session_restore.cc/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

const CLOSE_TABS_MODEL = `#include "chrome/browser/ui/tabs/tab_strip_model.h"

void TabStripModel::ExecuteCloseTabs(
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
}

void TabStripModel::CloseTabs(base::span<content::WebContents* const> items,
                              uint32_t close_types) {
  if (filtered_items.empty()) {
    return;
  }

  const bool closing_all = static_cast<int>(filtered_items.size()) == count();
  if (closing_all) {
    // CloseAllTabsStopped is sent with reason kCloseAllCompleted if
    // closed_all; otherwise kCloseAllCanceled is sent.
    for (auto& observer : observers_) {
      observer.CloseAllTabsStopped(
          this, closed_all ? TabStripModelObserver::kCloseAllCompleted
                           : TabStripModelObserver::kCloseAllCanceled);
    }
  }
}
  OnActiveTabChanged(selection);
  for (WebContents* contents : items) {
    const int index = GetIndexOfWebContents(contents);
  }
  const bool removed_tab_is_split = tab_to_remove->IsSplit();
  if (removed_tab_is_split) {
    next_selected_index = first_split_index;
  }
`;

test("tab_strip_model.cc CloseTabs + tabs/BUILD.gn patches are cold-applicable and 2x idempotent", () => {
  const tabsBuildGn = `      "tab_strip_model_stats_recorder.h",
  source_set("tab_strip_impl") {
    sources = [
      "tab_close_types_data.cc",
      "tab_strip_model.cc",
      "tab_strip_model_delegate.cc",
      "tab_strip_model_selection_state.cc",
      "tab_strip_model_stats_recorder.cc",
      "tab_strip_prefs.cc",
      "tab_strip_scrubbing_metrics.cc",
    ]

    deps = [
      ":tab_group",
    ]
  }
`;

  const startupCreator = `#include "chrome/browser/ui/startup/startup_browser_creator_impl.h"

void StartupBrowserCreatorImpl::DetermineURLsAndLaunch() {
  SessionRestore::BehaviorBitmask restore_options =
      SessionRestore::SYNCHRONOUS;
}

BrowserWindowInterface* StartupBrowserCreatorImpl::RestoreOrCreateBrowser() {
  browser = OpenTabsInBrowser(
      browser, process_startup,
      (tabs.empty()
           ? StartupTabs({StartupTab(chrome::ChromeUINewTabURLAsGURL())})
           : tabs),
      (behavior == BrowserOpenBehavior::USE_EXISTING_AND_OVERWRITE_ACTIVE_TAB
           ? (TabOverWrite::kYes)
           : (TabOverWrite::kNo)));
  return browser;
}
`;
  const dir = createFixtureTree({
    "chrome/browser/ui/views/frame/BUILD.gn": "// ZAN_FRAME_DEPS_V6\n",
    "chrome/browser/ui/views/frame/multi_contents_view.cc": "// ZAN_EMPTY_TAB_HIDE_CONTENT_V4\n",
    "chrome/browser/ui/views/frame/browser_frame_view_win.cc": "// ZAN_COMPACT_TOPBAR_WIN_V9\n",
    "chrome/app/chrome_main_delegate.cc": "// ZAN_AUTO_PIP_FEATURE_V3\n",
    "chrome/app/chrome_exe_main_mac.c": "// ZAN_LAUNCHER_TRAMPOLINE_V1\n",
    "components/os_crypt/common/keychain_password_mac.mm": "// ZAN_MAC_KEYCHAIN_SERVICE_NAME\n",
    "chrome/browser/ui/tabs/BUILD.gn": tabsBuildGn,
    "chrome/browser/ui/tabs/tab_strip_model.cc": CLOSE_TABS_MODEL,
  });
  try {
    runApply(dir);
    const t1 = fs.readFileSync(path.join(dir, "chrome/browser/ui/tabs/tab_strip_model.cc"), "utf8");
    const g1 = fs.readFileSync(path.join(dir, "chrome/browser/ui/tabs/BUILD.gn"), "utf8");

    assert.ok(t1.includes("ZAN_KEEP_WINDOW_ON_LAST_TAB_CLOSE_V1"));
    assert.ok(t1.includes("zan::ShouldKeepEmptyWindowOnLastTabClose("));
    assert.ok(t1.includes("zan::MarkAsEmptyPlaceholderTab(wc.get())"));
    assert.ok(t1.includes("GetIndexOfWebContents(t->GetContents()) != kNoTab"));
    assert.ok(t1.includes("zan::IsEmptyPlaceholderTab(GetWebContentsAt(ph_idx))"));
    assert.ok(!t1.includes("AutoReset"), "must never reset reentrancy_guard_");
    assert.ok(g1.includes("ZAN_TAB_STRIP_IMPL_ZAN_HOOKS_V1"));
    assert.equal(g1.split('"//chrome/browser/ui/zan:zan_hooks"').length - 1, 1);
    assert.match(g1, /"zan_tab_lifecycle\.cc"/);
    assert.match(g1, /"zan_tab_lifecycle\.h"/);
    assert.match(t1, /zan_lifecycle_\.ClosingBatch\(items\)/);

    runApply(dir);
    assert.strictEqual(fs.readFileSync(path.join(dir, "chrome/browser/ui/tabs/tab_strip_model.cc"), "utf8"), t1);
    assert.strictEqual(fs.readFileSync(path.join(dir, "chrome/browser/ui/tabs/BUILD.gn"), "utf8"), g1);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("native lifecycle hooks preserve explicit position, selected tabs, split successors and normal back history", () => {
  const model = "chrome/browser/ui/tabs/tab_strip_model.cc";
  const navigator = "chrome/browser/ui/navigator/browser_navigator.cc";
  const commands = "chrome/browser/ui/browser_commands.cc";
  const dir = createFixtureTree({
    ...APPLY_PATCH_MARKERS,
    [model]: CLOSE_TABS_MODEL,
    [navigator]: `  if (!params->source_contents && params->browser) {
    params->source_contents = selected;
  }
      // The navigation should insert a new tab into the target Browser.
      strip->AddTab(std::move(tab_to_insert), params->tabstrip_index);`,
    [commands]: `#include "chrome/browser/ui/browser_commands.h"
bool CanGoBack(content::WebContents* web_contents) {
  return chromium_can_go_back;
}
  // If no regular back navigation, check for back-to-opener.
void GoBack(BrowserWindowInterface* browser,
            ui::mojom::WindowOpenDisposition disposition) {
  auto* tab = GetTabAndRevertIfNecessary(browser, disposition);
}
  if (web_contents->GetController().CanGoBack()) {
    web_contents->GetController().GoBack();
    return;
  }
  // If no regular back navigation, try back-to-opener.
  // Startup tabs could be created during browser creation. Add an empty tab
  // only if no tabs are created.
  if (browser->GetTabStripModel()->empty()) {
    AddTabAt(browser, GURL(), -1, true);
  }`,
  });
  try {
    runApply(dir);
    const read = (rel) => fs.readFileSync(path.join(dir, rel), "utf8");
    const open = read(navigator);
    assert.ok(open.indexOf("const bool zan_has_link_source") < open.indexOf("params->source_contents = selected"));
    assert.match(open, /zan_has_link_source && params->source_contents && params->tabstrip_index == -1 &&[\s\S]*?ADD_FORCE_INDEX[\s\S]*?PAGE_TRANSITION_LINK[\s\S]*?kNewForegroundTab[\s\S]*?kNewBackgroundTab[\s\S]*?LinkSource[\s\S]*?OpenRelated[\s\S]*?tabstrip_index = index;[\s\S]*?ADD_FORCE_INDEX[\s\S]*?strip->AddTab/);
    const close = read(model);
    assert.match(close, /OnChange\(change, selection\);\n  OnActiveTabChanged/);
    assert.match(close, /ClosingBatch\(items\);\n  for/);
    assert.match(close, /tab_detach_reason == tabs::TabInterface::DetachReason::kDelete &&\s+!tab_to_remove->IsSplit\(\) && selection_model_\.size\(\) == 1[\s\S]*?AfterClosing[\s\S]*?next_selected_index = \*next;[\s\S]*?next_selected_index = first_split_index/);
    const back = read(commands);
    assert.match(back, /disposition != ui::mojom::WindowOpenDisposition::kCurrentTab[\s\S]*?return;[\s\S]*?GetTabAndRevertIfNecessary/);
    assert.match(back, /GetController\(\)\.GoBack\(\);\s+return;\s+}[\s\S]*?BackWithoutHistory\(web_contents, true\)/);
    assert.doesNotMatch(runApply(dir), /^patched:/m);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("startup and OpenEmptyWindow empty-placeholder patches are cold-applicable and 2x idempotent", () => {
  const coldStartupBuild = `    deps += [
      ":startup_tab",
      "//apps",
    ]`;
  const coldStartupImpl = `#include "chrome/browser/ui/startup/startup_browser_creator_impl.h"
  SessionRestore::BehaviorBitmask restore_options =
      restore_tabbed_browser ? SessionRestore::RESTORE_BROWSER : 0;
  bool first_tab = true;
  bool process_headless_commands = headless::ShouldProcessHeadlessCommands();
  for (auto& tab : tabs) {
    Navigate(&params);
  }
    if (!browser->GetTabStripModel()->count()) {
      chrome::AddTabAt(browser, GURL(), -1, true);
    } else {
      browser->GetTabStripModel()->ActivateTabAt(0);
    }
    return {StartupTabs({StartupTab(chrome::ChromeUINewTabURLAsGURL())}),
            launch_result};
    if (prefs_tabs_originally_empty) {
      AppendTabs(provider.GetNewTabPageTabs(*command_line_, profile_), &tabs);
    }
      (tabs.empty()
           ? StartupTabs({StartupTab(chrome::ChromeUINewTabURLAsGURL())})
           : tabs),
`;
  const coldUiBuild = `  source_set("browser_command_controller_impl") {
    sources = [ "browser_command_controller.cc" ]
    public_deps = [ ":browser_command_controller" ]
    deps = [
    ]
  }
  source_set("browser_tabrestore") {
    public = [ "browser_tabrestore.h" ]
    public_deps = [
    ]
  }
  source_set("browser_commands_impl") {
    sources = [ "browser_commands.cc" ]
    public_deps = [ ":browser_commands" ]
    deps = [
    ]
  }
`;
  const coldCommands = `#include "chrome/browser/ui/browser_commands.h"
bool CanGoBack(content::WebContents* web_contents) {
  return chromium_can_go_back;
}
  // If no regular back navigation, check for back-to-opener.
void GoBack(BrowserWindowInterface* browser,
            ui::mojom::WindowOpenDisposition disposition) {
  auto* tab = GetTabAndRevertIfNecessary(browser, disposition);
}
  // If no regular back navigation, try back-to-opener.
  // Startup tabs could be created during browser creation. Add an empty tab
  // only if no tabs are created.
  if (browser->GetTabStripModel()->empty()) {
    AddTabAt(browser, GURL(), -1, true);
  }
`;
  const coldSessionRestore = `#include "chrome/browser/sessions/session_restore.h"
    WebContents* web_contents;
    if (disposition ==
tab.user_agent_override, tab.extra_data,
          true /* from_session_restore */);
tab.user_agent_override, tab.extra_data,
          true /* from_session_restore */, std::nullopt);
    // Apply the stored group.
        tab.extra_data, true /* from_session_restore */, is_active_browser);
      // 2. Track TYPE_NORMAL browsers.
      if (startup_tabs_.empty() ||
          (startup_tabs_.size() == 1 && whats_new::IsEnabled() &&
           startup_tabs_[0].url == whats_new::GetWebUIStartupURL())) {
        // No tab browsers were created and no URLs were supplied on the command
        // line, or only the What's New page is specified at startup and may or
        // may not add a tab. Open the new tab page.
        startup_tabs_.emplace_back(chrome::ChromeUINewTabURLAsGURL());
      }
      AppendURLsToBrowser(browser, startup_tabs_);
      browser->GetWindow()->Show();
    if (browser_to_activate) {
      browser_to_activate->GetWindow()->Activate();
    }
           !browser_->GetProfile()->IsOffTheRecord() &&
           browser_->GetWindow()->IsVisible();
${MEMBER_RESTORE_ANCHORS}`;
  const dir = createFixtureTree({
    ...APPLY_PATCH_MARKERS,
    "chrome/browser/ui/startup/BUILD.gn": coldStartupBuild,
    "chrome/browser/ui/startup/startup_browser_creator_impl.cc": coldStartupImpl,
    "chrome/browser/ui/BUILD.gn": coldUiBuild,
    "chrome/browser/ui/browser_commands.cc": coldCommands,
    "chrome/browser/sessions/session_restore.cc": coldSessionRestore,
  });
  try {
    runApply(dir);
    const read = (rel) => fs.readFileSync(path.join(dir, rel), "utf8");
    const sb = read("chrome/browser/ui/startup/BUILD.gn");
    const si = read("chrome/browser/ui/startup/startup_browser_creator_impl.cc");
    const ub = read("chrome/browser/ui/BUILD.gn");
    const bc = read("chrome/browser/ui/browser_commands.cc");
    const sr = read("chrome/browser/sessions/session_restore.cc");

    assert.ok(sb.includes('"//chrome/browser/ui/zan:zan_hooks"'));
    assert.ok(si.includes("ZAN_STARTUP_EMPTY_PLACEHOLDER_V1"));
    assert.ok(si.includes("zan::ShouldSuppressSyntheticStartupNtp()"));
    assert.ok(si.includes("zan::ShouldSkipSyntheticStartupSentinel("));
    assert.ok(si.includes("zan::ShouldUseEmptyPlaceholderForEmptyBrowser(browser)"));
    assert.ok(ub.includes("ZAN_UI_BUILD_GN_V2"));
    assert.ok(bc.includes("ZAN_OPEN_EMPTY_WINDOW_PLACEHOLDER_V1"));
    assert.ok(bc.includes("zan::MarkAsEmptyPlaceholderTab(wc.get())"));
    assert.ok(sr.includes("ZAN_SESSION_RESTORE_EMPTY_PLACEHOLDER_V1"));
    assert.ok(sr.includes('#include "chrome/browser/ui/zan/zan_hooks.h"'));
    assert.ok(sr.includes("zan::ShouldSuppressSyntheticStartupNtp()"));
    assert.ok(sr.includes("zan::ShouldUseEmptyPlaceholderForEmptyBrowser(browser)"));
    assert.ok(sr.includes("zan::MarkAsEmptyPlaceholderTab(wc.get())"));

    assert.doesNotMatch(runApply(dir), /^patched:/m);
    assert.doesNotMatch(runApply(dir), /^patched:/m);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// Excerpts of the M160 (160.0.8195.19) upstream files at the Peek hook points.
const M160_RENDER_VIEW_CONTEXT_MENU_CC = `#include "chrome/browser/renderer_context_menu/render_view_context_menu.h"

using extensions::MenuItem;
using extensions::MenuManager;

namespace {

constexpr int kMaxContentCustomCommands = 1000;

}  // namespace

void RenderViewContextMenu::RecordShownItem(int id, bool is_submenu) {
  // The "RenderViewContextMenu.Shown" histogram is not recorded for submenus.
  if (is_submenu) {
    return;
  }
}

void RenderViewContextMenu::AppendLinkItems() {
  if (!params_.link_url.is_empty()) {
#if !BUILDFLAG(IS_ANDROID)
    if (show_open_in_new_tab) {
      if (IsNormalBrowser()) {
        const int command_index =
            menu_model_
                .GetIndexOfCommandId(IDC_CONTENT_CONTEXT_OPENLINKSPLITVIEW)
                .value();
        menu_model_.SetElementIdentifierAt(command_index,
                                           kOpenLinkInSplitMenuItem);
      }
    }
#endif

    if (params_.link_url.is_valid()) {
      AppendProtocolHandlerSubMenu();
    }
  }
}

bool RenderViewContextMenu::IsCommandIdEnabled(int id) const {
  bool navigation_allowed = true;
  bool isolated_mode_enabled =
      enterprise_isolated_mode::IsolatedModeReplacesIncognito(GetProfile());

  switch (id) {
    case IDC_BACK:
      return embedder_web_contents_->GetController().CanGoBack();
  }
}

void RenderViewContextMenu::ExecuteCommand(int id, int event_flags) {
  RenderViewContextMenuBase::ExecuteCommand(id, event_flags);
  if (command_executed_) {
    return;
  }
}
`;

const M160_CHROME_DOWNLOAD_MANAGER_DELEGATE_CC = `#include "chrome/browser/download/chrome_download_manager_delegate.h"

using safe_browsing::DownloadFileType;
using ConnectionType = net::NetworkChangeNotifier::ConnectionType;

namespace {
}  // namespace

void ChromeDownloadManagerDelegate::SanitizeDownloadParameters(
    download::DownloadUrlParameters* params) {
  if (profile_->GetPrefs()->GetBoolean(
          policy::policy_prefs::kForceGoogleSafeSearch)) {
    GURL safe_url;
    safe_search_api::ForceGoogleSafeSearch(params->url(), &safe_url);
    if (!safe_url.is_empty()) {
      params->set_url(std::move(safe_url));
    }
  }
}

void ChromeDownloadManagerDelegate::OpenDownloadUsingPlatformHandler(
    DownloadItem* download) {
}

void ChromeDownloadManagerDelegate::CheckDownloadAllowed(
    const content::WebContents::Getter& web_contents_getter,
    const GURL& url,
    const std::string& request_method,
    std::optional<url::Origin> request_initiator,
    bool from_download_cross_origin_redirect,
    bool content_initiated,
    const std::string& mime_type,
    std::optional<ui::PageTransition> page_transition,
    content::CheckDownloadAllowedCallback check_download_allowed_cb) {
  CHECK_CURRENTLY_ON(BrowserThread::UI, base::NotFatalUntil::M161);
  content::WebContents* web_contents = web_contents_getter.Run();
}
`;

test("Peek entry-point patches (link context menu + Alt+click download claim) are cold-applicable and 2x idempotent", () => {
  const menuRel = "chrome/browser/renderer_context_menu/render_view_context_menu.cc";
  const downloadRel = "chrome/browser/download/chrome_download_manager_delegate.cc";
  const dir = createFixtureTree({
    ...APPLY_PATCH_MARKERS,
    [menuRel]: M160_RENDER_VIEW_CONTEXT_MENU_CC,
    [downloadRel]: M160_CHROME_DOWNLOAD_MANAGER_DELEGATE_CC,
  });
  try {
    const first = runApply(dir);
    assert.match(first, /^patched: chrome\/browser\/renderer_context_menu\/render_view_context_menu\.cc$/m);
    assert.match(first, /^patched: chrome\/browser\/download\/chrome_download_manager_delegate\.cc$/m);
    const read = (rel) => fs.readFileSync(path.join(dir, rel), "utf8");
    const menu = read(menuRel);
    const download = read(downloadRel);

    // The command id literal must match the overlay header that owns it.
    const policy = fs.readFileSync(
      path.join(scriptDir, "../overlay/chrome/browser/ui/zan/zan_peek_policy.h"), "utf8");
    const policyId = policy.match(/kZanOpenLinkInPeekCommandId = (\d+);/)[1];
    assert.equal(menu.match(/kZanOpenLinkInPeekCommandId = (\d+);/)[1], policyId);

    // Declarations sit outside the anonymous namespace and match the overlay.
    assert.ok(menu.indexOf("namespace zan {") < menu.indexOf("namespace {\n"));
    const entry = fs.readFileSync(
      path.join(scriptDir, "../overlay/chrome/browser/ui/zan/zan_peek_entry_points.h"), "utf8");
    const squash = (text) => text.replace(/\s+/g, " ");
    for (const decl of [
      "bool ShouldOfferPeekForLink(content::WebContents* source, const GURL& link_url);",
      "bool OpenLinkInPeek(content::WebContents* source, const GURL& url, const content::Referrer& referrer, const std::optional<url::Origin>& initiator_origin);",
    ]) {
      assert.ok(squash(menu).includes(decl), decl);
      assert.ok(squash(entry).includes(decl), decl);
    }
    for (const decl of [
      "void ClaimDownloadForPeek(const download::DownloadUrlParameters& params);",
      "bool TakeDownloadForPeek(content::WebContents* web_contents, const GURL& url);",
    ]) {
      assert.ok(squash(download).includes(decl), decl);
      assert.ok(squash(entry).includes(decl), decl);
    }

    // Item follows the split view item; enabled-state has its own branch; the
    // command runs before RenderViewContextMenuBase::ExecuteCommand (whose
    // RecordUsedItem() is NOTREACHED for unknown ids).
    assert.ok(menu.indexOf("kOpenLinkInSplitMenuItem") < menu.indexOf('u"Open link in Peek"'));
    assert.ok(menu.indexOf('u"Open link in Peek"') < menu.indexOf("AppendProtocolHandlerSubMenu();"));
    assert.match(menu, /if \(id == zan::kZanOpenLinkInPeekCommandId\) \{\n    return navigation_allowed && IsOpenLinkAllowedByDlp\(params_\.link_url\) &&/);
    const exec = menu.slice(menu.indexOf("void RenderViewContextMenu::ExecuteCommand("));
    assert.ok(exec.indexOf("zan::OpenLinkInPeek(") < exec.indexOf("RenderViewContextMenuBase::ExecuteCommand("));
    assert.match(exec, /CreateReferrer\(params_\.link_url, params_\),\n\s+params_\.frame_origin\);/);
    const shown = menu.slice(menu.indexOf("void RenderViewContextMenu::RecordShownItem("));
    assert.ok(shown.indexOf("kZanOpenLinkInPeekCommandId") < shown.indexOf("if (is_submenu)"));

    // Claim at the end of SanitizeDownloadParameters (after the SafeSearch URL
    // rewrite) and deny at the top of CheckDownloadAllowed.
    const sanitize = download.slice(download.indexOf("::SanitizeDownloadParameters("));
    assert.ok(sanitize.indexOf("params->set_url(std::move(safe_url));") < sanitize.indexOf("zan::ClaimDownloadForPeek(*params);"));
    assert.ok(sanitize.indexOf("zan::ClaimDownloadForPeek(*params);") < sanitize.indexOf("::OpenDownloadUsingPlatformHandler("));
    const check = download.slice(download.indexOf("::CheckDownloadAllowed("));
    assert.ok(check.indexOf("zan::TakeDownloadForPeek(web_contents_getter.Run(), url)") <
              check.indexOf("content::WebContents* web_contents = web_contents_getter.Run();"));
    assert.match(check, /if \(content_initiated &&\n      zan::TakeDownloadForPeek\(web_contents_getter\.Run\(\), url\)\) \{\n    OnCheckDownloadAllowedFailed\(std::move\(check_download_allowed_cb\)\);\n    return;\n  \}/);

    // Warm re-apply is a no-op and byte-identical.
    for (let i = 0; i < 2; i++) {
      assert.doesNotMatch(runApply(dir), /^patched:/m);
      assert.strictEqual(read(menuRel), menu);
      assert.strictEqual(read(downloadRel), download);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("Peek entry-point patches fail loudly when an M160 anchor moved", () => {
  const menuRel = "chrome/browser/renderer_context_menu/render_view_context_menu.cc";
  const downloadRel = "chrome/browser/download/chrome_download_manager_delegate.cc";
  for (const [rel, src, label] of [
    [menuRel, M160_RENDER_VIEW_CONTEXT_MENU_CC.replace("  RenderViewContextMenuBase::ExecuteCommand(id, event_flags);\n", ""), "context_menu_peek:execute"],
    [downloadRel, M160_CHROME_DOWNLOAD_MANAGER_DELEGATE_CC.replace("CHECK_CURRENTLY_ON(BrowserThread::UI, base::NotFatalUntil::M161);", "DCHECK_CURRENTLY_ON(BrowserThread::UI);"), "download_delegate_peek:take"],
  ]) {
    const dir = createFixtureTree({
      ...APPLY_PATCH_MARKERS,
      [menuRel]: M160_RENDER_VIEW_CONTEXT_MENU_CC,
      [downloadRel]: M160_CHROME_DOWNLOAD_MANAGER_DELEGATE_CC,
      [rel]: src,
    });
    try {
      assert.throws(
        () => execFileSync(process.execPath, [applyPatchesPath, dir], { encoding: "utf8", stdio: "pipe" }),
        (err) => String(err.stderr).includes(`Anchor not found (${label})`),
      );
      assert.strictEqual(fs.readFileSync(path.join(dir, rel), "utf8"), src);
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  }
});


// Excerpts of M160 (160.0.8195.19) at the download hyperlink-signal seams.
const M160_HYPERLINK_SIGNAL_FILES = {
  "third_party/blink/public/mojom/frame/frame.mojom": `struct DownloadURLParams {
  url.mojom.Url url;
  network.mojom.RedirectMode cross_origin_redirects;

  // Whether to prompt the user for a destination filepath.
  bool should_prompt_for_save_location = false;

  // True when the download was preceded by a recent gesture from the user.
  bool has_user_gesture = false;
};

// Actions browser can ask renderer to perform on a Plugin.
`,
  "third_party/blink/renderer/core/frame/local_frame.cc": `void LocalFrame::SaveImageAt(const gfx::Point& window_point) {
  auto params = mojom::blink::DownloadURLParams::New();
  params->should_prompt_for_save_location = true;
  GetLocalFrameHostRemote().DownloadURL(std::move(params));
}

void LocalFrame::DownloadURL(
    const ResourceRequest& request,
    network::mojom::blink::RedirectMode cross_origin_redirect_behavior,
    mojo::PendingRemote<mojom::blink::BlobURLToken> blob_url_token) {
  auto params = mojom::blink::DownloadURLParams::New();
  params->cross_origin_redirects = cross_origin_redirect_behavior;
  params->blob_url_token = std::move(blob_url_token);
  params->has_user_gesture = request.HasUserGesture();

  GetLocalFrameHostRemote().DownloadURL(std::move(params));
}
`,
  "content/browser/renderer_host/render_frame_host_impl.cc": `void RenderFrameHostImpl::DownloadURL(
    blink::mojom::DownloadURLParamsPtr blink_parameters) {
  parameters->set_content_initiated(true);
  parameters->set_has_user_gesture(blink_parameters->has_user_gesture &&
                                   HasTransientUserActivation());
  parameters->set_suggested_name(
      blink_parameters->suggested_name.value_or(std::u16string()));
}
`,
  "third_party/blink/renderer/platform/loader/fetch/resource_request.h": `#include "base/time/time.h"

class PLATFORM_EXPORT ResourceRequestHead {
 public:
  bool HasTextFragmentToken() const { return has_text_fragment_token_; }
  void SetHasTextFragmentToken(bool);

 private:
  bool has_text_fragment_token_ : 1;
};
`,
  "third_party/blink/renderer/core/loader/frame_loader.cc": `void FrameLoader::StartNavigation(FrameLoadRequest& request,
                                  WebFrameLoadType frame_load_type) {
  ResourceRequest& resource_request = request.GetResourceRequest();
  bool text_fragment_token = GetDocumentLoader()->ConsumeTextFragmentToken();

  resource_request.SetHasTextFragmentToken(text_fragment_token);

  Client()->BeginNavigation(
      resource_request, request.GetRequestorBaseURL(), request.GetFrameType());
}
`,
  "components/download/public/common/download_url_parameters.h": `#include "base/functional/callback.h"
#include "base/types/optional_ref.h"

class COMPONENTS_DOWNLOAD_EXPORT DownloadUrlParameters {
 public:
  void set_has_user_gesture(bool has_user_gesture) {
    has_user_gesture_ = has_user_gesture;
  }

  bool has_user_gesture() const { return has_user_gesture_; }

 private:
  bool has_user_gesture_;
  bool update_first_party_url_on_redirect_;
};
`,
};

test("download hyperlink-signal patches (mojom -> blink -> content -> DownloadUrlParameters) are cold-applicable and 2x idempotent", () => {
  const dir = createFixtureTree({ ...APPLY_PATCH_MARKERS, ...M160_HYPERLINK_SIGNAL_FILES });
  try {
    const first = runApply(dir);
    for (const rel of Object.keys(M160_HYPERLINK_SIGNAL_FILES)) {
      assert.match(first, new RegExp(`^patched: ${rel.replace(/[.]/g, "\\.")}$`, "m"));
    }
    const read = (rel) => fs.readFileSync(path.join(dir, rel), "utf8");
    const out = Object.fromEntries(Object.keys(M160_HYPERLINK_SIGNAL_FILES).map((rel) => [rel, read(rel)]));

    const mojom = out["third_party/blink/public/mojom/frame/frame.mojom"];
    const struct = mojom.slice(mojom.indexOf("struct DownloadURLParams {"), mojom.indexOf("// Actions browser"));
    assert.match(struct, /  bool has_user_gesture = false;\n\n  \/\/ ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1[^]*  bool is_hyperlink_navigation = false;\n[^]*  mojo_base\.mojom\.TimeTicks input_start;\n\};\n/);

    // The click's input start rides FrameLoadRequest -> ResourceRequest.
    const resource = out["third_party/blink/renderer/platform/loader/fetch/resource_request.h"];
    assert.match(resource, /base::TimeTicks ZanInputStartTime\(\) const \{ return zan_input_start_time_; \}/);
    assert.match(resource, /  bool has_text_fragment_token_ : 1;\n  base::TimeTicks zan_input_start_time_;\n/);
    const loader = out["third_party/blink/renderer/core/loader/frame_loader.cc"];
    assert.ok(loader.indexOf("resource_request.SetZanInputStartTime(request.GetInputStartTime());") <
              loader.indexOf("Client()->BeginNavigation("));

    const frame = out["third_party/blink/renderer/core/frame/local_frame.cc"];
    const saveImage = frame.slice(0, frame.indexOf("void LocalFrame::DownloadURL("));
    assert.ok(!saveImage.includes("is_hyperlink_navigation"), "image saves stay non-hyperlink");
    assert.match(frame, /params->has_user_gesture = request\.HasUserGesture\(\);\n  \/\/ ZAN_DOWNLOAD_HYPERLINK_SIGNAL_V1\n  params->is_hyperlink_navigation =\n      request\.GetRequestContext\(\) ==\n      mojom::blink::RequestContextType::HYPERLINK;\n  params->input_start = request\.ZanInputStartTime\(\);\n\n  GetLocalFrameHostRemote\(\)\.DownloadURL/);

    const rfh = out["content/browser/renderer_host/render_frame_host_impl.cc"];
    assert.ok(rfh.indexOf("HasTransientUserActivation());") < rfh.indexOf("parameters->set_is_hyperlink_navigation("));
    assert.match(rfh, /parameters->set_is_hyperlink_navigation\(\n      blink_parameters->is_hyperlink_navigation\);\n  parameters->set_input_start\(blink_parameters->input_start\);/);

    const params = out["components/download/public/common/download_url_parameters.h"];
    assert.match(params, /void set_is_hyperlink_navigation\(bool is_hyperlink_navigation\) \{\n    is_hyperlink_navigation_ = is_hyperlink_navigation;\n  \}/);
    assert.match(params, /bool is_hyperlink_navigation\(\) const \{ return is_hyperlink_navigation_; \}/);
    assert.match(params, /  bool has_user_gesture_;\n  bool is_hyperlink_navigation_ = false;\n  base::TimeTicks input_start_;\n/);
    assert.match(params, /#include "base\/functional\/callback.h"\n#include "base\/time\/time.h"\n/);
    assert.match(params, /base::TimeTicks input_start\(\) const \{ return input_start_; \}/);

    // The overlay reads exactly this getter.
    const entry = fs.readFileSync(
      path.join(scriptDir, "../overlay/chrome/browser/ui/zan/zan_peek_entry_points.cc"), "utf8");
    assert.ok(entry.includes(".is_hyperlink_navigation = params.is_hyperlink_navigation(),"));
    assert.ok(entry.includes("arm->Claim(params.input_start(),"));

    for (let i = 0; i < 2; i++) {
      assert.doesNotMatch(runApply(dir), /^patched:/m);
      for (const [rel, text] of Object.entries(out)) {
        assert.strictEqual(read(rel), text, rel);
      }
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("download hyperlink-signal patches fail loudly when an M160 anchor moved", () => {
  for (const [rel, from, to, label] of [
    ["third_party/blink/public/mojom/frame/frame.mojom", "  bool has_user_gesture = false;\n};", "  bool has_user_gesture;\n};", "download_hyperlink_signal:mojom"],
    ["third_party/blink/renderer/core/frame/local_frame.cc", "  params->has_user_gesture = request.HasUserGesture();\n", "", "download_hyperlink_signal:local_frame"],
    ["content/browser/renderer_host/render_frame_host_impl.cc", "HasTransientUserActivation());", "HasTransientUserActivation(this));", "download_hyperlink_signal:render_frame_host"],
    ["components/download/public/common/download_url_parameters.h", "  bool has_user_gesture_;\n", "  bool has_user_gesture_ = false;\n", "download_hyperlink_signal:member"],
    ["third_party/blink/renderer/platform/loader/fetch/resource_request.h", "  bool has_text_fragment_token_ : 1;\n", "  bool has_text_fragment_token_;\n", "download_hyperlink_signal:resource_request_member"],
    ["third_party/blink/renderer/core/loader/frame_loader.cc", "  resource_request.SetHasTextFragmentToken(text_fragment_token);\n", "", "download_hyperlink_signal:frame_loader"],
  ]) {
    const moved = M160_HYPERLINK_SIGNAL_FILES[rel].replace(from, to);
    assert.notStrictEqual(moved, M160_HYPERLINK_SIGNAL_FILES[rel], label);
    const dir = createFixtureTree({ ...APPLY_PATCH_MARKERS, ...M160_HYPERLINK_SIGNAL_FILES, [rel]: moved });
    try {
      assert.throws(
        () => execFileSync(process.execPath, [applyPatchesPath, dir], { encoding: "utf8", stdio: "pipe" }),
        (err) => String(err.stderr).includes(`Anchor not found (${label})`),
      );
      assert.strictEqual(fs.readFileSync(path.join(dir, rel), "utf8"), moved);
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  }
});
