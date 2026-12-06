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
  src.replace(
    "registry->RegisterBooleanPref(prefs::kVerticalTabsEnabled, false);",
    "registry->RegisterBooleanPref(prefs::kVerticalTabsEnabled, true);  // ZAN_DEFAULT_VERTICAL_TABS"
  )
);

patchFile("chrome/browser/ui/webui/chrome_web_ui_configs.cc", "ZanShellUIConfig", (src) =>
  src
    .replace(
      '#include "chrome/browser/ui/webui/webui_toolbar/webui_toolbar_ui.h"',
      '#include "chrome/browser/ui/webui/webui_toolbar/webui_toolbar_ui.h"\n#include "chrome/browser/ui/zan/zan_shell_ui.h"'
    )
    .replace(
      "map.AddWebUIConfig(std::make_unique<WebUIToolbarConfig>());",
      "map.AddWebUIConfig(std::make_unique<WebUIToolbarConfig>());\n  map.AddWebUIConfig(std::make_unique<zan::ZanShellUIConfig>());"
    )
);

patchFile("chrome/browser/ui/webui/BUILD.gn", '"//chrome/browser/ui/zan"', (src) =>
  src.replace(
    '"//chrome/browser/ui/webui/about",',
    '"//chrome/browser/ui/webui/about",\n    "//chrome/browser/ui/zan",'
  )
);

patchFile("chrome/browser/ui/views/frame/BUILD.gn", '"//chrome/browser/ui/zan"', (src) =>
  src.replace(
    '    "//chrome/browser/ui/web_applications",\n    "//ui/base/dragdrop:types",',
    '    "//chrome/browser/ui/web_applications",\n    "//chrome/browser/ui/zan",\n    "//ui/base/dragdrop:types",'
  )
);

patchFile("chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc", "zan::ZanShellView", (src) => {
  let out = src.replace(
    '#include "chrome/browser/ui/views/frame/shadow_frame_view.h"',
    '#include "chrome/browser/ui/views/frame/shadow_frame_view.h"\n#include "chrome/browser/ui/zan/zan_shell_view.h"\n#include "chrome/browser/ui/zan/zan_switches.h"'
  );

  out = out.replace(
    "  shadow_frame_ = AddChildView(std::make_unique<ShadowFrameView>(",
    `  if (zan::IsShellEnabled()) {
    auto* zan_shell = AddChildView(std::make_unique<zan::ZanShellView>(
        browser_view->browser(), state_controller_));
    zan_shell->SetProperty(views::kViewIgnoredByLayoutKey, true);
  }

  shadow_frame_ = AddChildView(std::make_unique<ShadowFrameView>(`
  );

  out = out.replace(
    "  if (resize_area_->GetVisible() && IsHitInView(resize_area_, point)) {\n    return false;\n  }",
    `  if (resize_area_->GetVisible() && IsHitInView(resize_area_, point)) {
    return false;
  }

  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    if (zan_shell->GetVisible()) {
      if (point.y() < zan_shell->reserved_top_caption_height()) {
        return true;
      }
      if (IsHitInView(zan_shell, point)) {
        return false;
      }
    }
  }`
  );

  out = out.replace(
    "  top_button_container_->SetToolbarHeightForLayout(toolbar_height);",
    `  top_button_container_->SetToolbarHeightForLayout(toolbar_height);
  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    zan_shell->SetToolbarHeightInset(toolbar_height);
  }`
  );

  out = out.replace(
    "  top_button_container_->SetCaptionButtonWidthForLayout(caption_button_width);",
    `  top_button_container_->SetCaptionButtonWidthForLayout(caption_button_width);
  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    zan_shell->SetCaptionWidthInset(caption_button_width);
  }`
  );

  out = out.replace(
    "  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,",
    `  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    top_button_container_->SetVisible(false);
    content_area_view_->SetVisible(false);
    const int top_y = zan_shell->reserved_top_caption_height();
    const int shell_w = std::max(0, bounds().width() - resize_area_width_);
    const int shell_h = std::max(0, bounds().height() - top_y);
    zan_shell->SetBoundsRect(gfx::Rect(0, top_y, shell_w, shell_h));
    zan_shell->SetVisible(true);
  }

  resize_area_->SetBoundsRect(gfx::Rect(bounds().right() - resize_area_width_,`
  );

  return out;
});

patchFile("chrome/browser/ui/BUILD.gn", '"//chrome/browser/ui/zan:zan_hooks"', (src) =>
  src.replace(
    '  source_set("browser_command_controller_impl") {\n    sources = [ "browser_command_controller.cc" ]\n    public_deps = [ ":browser_command_controller" ]\n    deps = [',
    '  source_set("browser_command_controller_impl") {\n    sources = [ "browser_command_controller.cc" ]\n    public_deps = [ ":browser_command_controller" ]\n    deps = [\n      "//chrome/browser/ui/zan:zan_hooks",'
  )
);

patchFile("chrome/browser/ui/browser_command_controller.cc", "zan::TryHandleBrowserShortcut", (src) =>
  src
    .replace(
      '#include "chrome/browser/ui/browser_command_controller.h"',
      '#include "chrome/browser/ui/browser_command_controller.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"'
    )
    .replace(
      "void BrowserCommandController::HandleCommandWithDisposition(\n    int id,\n    ui::mojom::WindowOpenDisposition disposition,\n    base::TimeTicks time_stamp) {\n  DCHECK(IsCommandEnabled(id)) << \"Invalid/disabled command \" << id;",
      "void BrowserCommandController::HandleCommandWithDisposition(\n    int id,\n    ui::mojom::WindowOpenDisposition disposition,\n    base::TimeTicks time_stamp) {\n  DCHECK(IsCommandEnabled(id)) << \"Invalid/disabled command \" << id;\n  if (zan::TryHandleBrowserShortcut(browser_, id)) {\n    return;\n  }"
    )
);

patchFile(
  "chrome/browser/ui/views/frame/browser_view.cc",
  "ShouldDrawVerticalTabStrip() && zan::IsTopToolbarHiddenForBrowser",
  (src) => {
    let out = src;
    if (!out.includes('#include "chrome/browser/ui/zan/zan_hooks.h"')) {
      out = out.replace(
        '#include "chrome/browser/ui/views/frame/browser_view.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"\n#include "chrome/browser/ui/zan/zan_hooks.h"'
      );
    }
    if (out.includes("if (zan::IsTopToolbarHiddenForBrowser(browser_)) {")) {
      return out.replace(
        "if (zan::IsTopToolbarHiddenForBrowser(browser_)) {",
        "if (ShouldDrawVerticalTabStrip() && zan::IsTopToolbarHiddenForBrowser(browser_)) {"
      );
    }
    return out.replace(
      "bool BrowserView::IsToolbarVisible() const {",
      "bool BrowserView::IsToolbarVisible() const {\n  if (ShouldDrawVerticalTabStrip() && zan::IsTopToolbarHiddenForBrowser(browser_)) {\n    return false;\n  }"
    );
  }
);

patchFile(
  "chrome/browser/webauthn/chrome_web_authentication_delegate.cc",
  "ZAN_TOUCHID_KEYCHAIN_GROUP",
  (src) =>
    src.replace(
      '  constexpr char kKeychainAccessGroup[] =\n      MAC_TEAM_IDENTIFIER_STRING "." MAC_BUNDLE_IDENTIFIER_STRING ".webauthn";',
      '  constexpr char kKeychainAccessGroup[] =\n      "D9AAN3VJK8.surf.afk.zan.webauthn";  // ZAN_TOUCHID_KEYCHAIN_GROUP'
    )
);

patchFile(
  "chrome/browser/extensions/api/messaging/launch_context_posix.cc",
  "ZAN_MAC_CHROME_NATIVE_MESSAGING_FALLBACK",
  (src) =>
    src
      .replace(
        '#include "net/base/file_stream.h"',
        '#include "base/base_paths.h"\n#include "build/build_config.h"\n#include "net/base/file_stream.h"'
      )
      .replace(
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
  }`
      )
);

console.log("All Zan overlays and hooks applied.");
