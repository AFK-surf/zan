#include "chrome/browser/ui/zan/zan_extension_actions.h"
#include "chrome/browser/ui/zan/zan_hooks.h"

#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "chrome/browser/extensions/api/side_panel/side_panel_service.h"
#include "chrome/browser/extensions/extension_action_runner.h"
#include "chrome/browser/extensions/extension_view_host.h"
#include "chrome/browser/extensions/extension_view_host_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/extensions/extension_popup_types.h"
#include "chrome/browser/ui/extensions/extension_side_panel_utils.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/extensions/extension_popup.h"
#include "chrome/browser/ui/zan/zan_extensions_policy.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "components/sessions/content/session_tab_helper.h"
#include "extensions/browser/extension_action.h"
#include "extensions/browser/extension_action_manager.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/permissions/site_permissions_helper.h"
#include "extensions/buildflags/buildflags.h"
#include "extensions/common/extension.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/image/image.h"
#include "ui/views/border.h"
#include "ui/views/bubble/bubble_border.h"
#include "ui/views/bubble/bubble_dialog_delegate_view.h"
#include "ui/views/bubble/bubble_frame_view.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/view.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace zan {

namespace {

// ExtensionPopup ships square (`set_use_round_corners(false)`). Its frame and
// web contents already exist once ShowPopup returns, so restyle them in place:
// the frame border first, then the native web contents clip to the same radii.
void StyleExtensionPopupBubble(views::BubbleDialogDelegate* bubble) {
  if (!bubble) {
    return;
  }
  const ExtensionPopupStyle style = GetExtensionPopupStyle();
  const gfx::RoundedCornersF radii(
      static_cast<float>(style.corner_radius_dip));
  bubble->set_use_round_corners(true);
  bubble->set_corner_radius(style.corner_radius_dip);
  if (views::BubbleFrameView* frame = bubble->GetBubbleFrameView()) {
    if (views::BubbleBorder* border = frame->bubble_border()) {
      border->set_md_shadow_elevation(style.shadow_elevation);
      border->set_draw_border_stroke(style.draw_border_stroke);
      frame->SetRoundedCorners(radii);
      frame->InvalidateLayout();
    }
  }
  if (auto* web_view = views::AsViewClass<views::WebView>(
          bubble->GetInitiallyFocusedView());
      web_view && web_view->holder()) {
    const bool clipped = web_view->holder()->SetNativeViewCornerRadii(radii);
    if (!clipped) {
      // Same fallback as ExtensionPopup::AddedToWidget: keep the unclipped
      // page out of the rounded corners.
      if (views::View* contents = bubble->GetContentsView()) {
        contents->SetBorder(views::CreateEmptyBorder(gfx::Insets::TLBR(
            style.corner_radius_dip, 0, style.corner_radius_dip, 0)));
      }
    }
  }
  bubble->SizeToContents();
}

}  // namespace

class ZanExtensionsBridge::IconEntry
    : public extensions::ExtensionActionIconFactory::Observer {
 public:
  IconEntry(const extensions::Extension* extension,
            extensions::ExtensionAction* action,
            base::RepeatingClosure on_updated)
      : on_updated_(std::move(on_updated)),
        factory_(extension, action, this) {}
  IconEntry(const IconEntry&) = delete;
  IconEntry& operator=(const IconEntry&) = delete;
  ~IconEntry() override = default;

  gfx::Image GetIcon(int tab_id) { return factory_.GetIcon(tab_id); }

  bool ShouldEncodeFor(int tab_id,
                       uint32_t gen_id,
                       int width,
                       int height,
                       bool cache_hit) const {
    return tracker_.ShouldEncodeFor(tab_id, gen_id, width, height, cache_hit);
  }

  void MarkEncoded(int tab_id, uint32_t gen_id, int width, int height) {
    tracker_.MarkEncoded(tab_id, gen_id, width, height);
  }

  void InvalidateIconCache() { tracker_.Invalidate(); }

  void OnIconUpdated() override {
    tracker_.Invalidate();
    if (on_updated_) {
      on_updated_.Run();
    }
  }

 private:
  base::RepeatingClosure on_updated_;
  extensions::ExtensionActionIconFactory factory_;
  ExtensionActionIconTracker tracker_;
};

ZanExtensionsBridge::ZanExtensionsBridge(base::RepeatingClosure on_changed)
    : on_changed_(std::move(on_changed)) {}

ZanExtensionsBridge::~ZanExtensionsBridge() {
  Reset();
}

void ZanExtensionsBridge::SetProfile(Profile* profile,
                                     const std::string& icon_scope_key,
                                     const std::string& window_id) {
  if (!profile) {
    Reset();
    return;
  }
  if (profile_ == profile && icon_scope_key_ == icon_scope_key &&
      window_id_ == window_id) {
    return;
  }
  Reset();
  profile_ = profile;
  icon_scope_key_ = icon_scope_key;
  window_id_ = window_id;
  profile_observation_.Observe(profile);
  model_ = ToolbarActionsModel::Get(profile);
  if (model_) {
    model_observation_.Observe(model_);
    EnsureIconFactories();
  }
}

void ZanExtensionsBridge::Reset() {
  model_observation_.Reset();
  profile_observation_.Reset();
  icon_entries_.clear();
  active_popup_ext_id_.clear();
  ++active_popup_seq_;
  icon_scope_key_.clear();
  window_id_.clear();
  model_ = nullptr;
  profile_ = nullptr;
}

bool ZanExtensionsBridge::IsActionEnabled(const extensions::Extension* ext,
                                          extensions::ExtensionAction* action,
                                          content::WebContents* active_contents,
                                          int tab_id) const {
  if (!profile_ || !ext || !action) {
    return false;
  }
  if (action->GetIsVisible(tab_id)) {
    return true;
  }
  if (active_contents) {
    const auto interaction =
        extensions::SitePermissionsHelper(profile_).GetSiteInteraction(
            *ext, active_contents);
    if (interaction ==
            extensions::SitePermissionsHelper::SiteInteraction::kWithheld ||
        interaction ==
            extensions::SitePermissionsHelper::SiteInteraction::kActiveTab) {
      return true;
    }
  }
#if BUILDFLAG(ENABLE_EXTENSIONS)
  if (auto* side_panel_service = extensions::SidePanelService::Get(profile_);
      side_panel_service &&
      side_panel_service->HasSidePanelActionForTab(*ext, tab_id)) {
    return true;
  }
#endif
  return false;
}

void ZanExtensionsBridge::EnsureIconFactories() {
  if (!profile_ || !model_) {
    icon_entries_.clear();
    return;
  }
  auto* registry = extensions::ExtensionRegistry::Get(profile_);
  auto* action_mgr = extensions::ExtensionActionManager::Get(profile_);
  if (!registry || !action_mgr) {
    icon_entries_.clear();
    return;
  }
  const auto& ids = model_->action_ids();
  for (auto it = icon_entries_.begin(); it != icon_entries_.end();) {
    if (!ids.contains(it->first)) {
      it = icon_entries_.erase(it);
    } else {
      ++it;
    }
  }
  for (const std::string& id : ids) {
    if (icon_entries_.contains(id)) {
      continue;
    }
    const extensions::Extension* ext =
        registry->enabled_extensions().GetByID(id);
    extensions::ExtensionAction* action =
        ext ? action_mgr->GetExtensionAction(*ext) : nullptr;
    if (!action) {
      continue;
    }
    icon_entries_.emplace(
        id,
        std::make_unique<IconEntry>(
            ext, action,
            base::BindRepeating(&ZanExtensionsBridge::OnIconFactoryUpdated,
                                weak_factory_.GetWeakPtr(), id)));
  }
}

base::ListValue ZanExtensionsBridge::BuildSnapshotList(
    content::WebContents* active_contents,
    bool* any_icon_pushed) {
  base::ListValue out;
  if (any_icon_pushed) {
    *any_icon_pushed = false;
  }
  if (!profile_ || !model_) {
    return out;
  }
  EnsureIconFactories();
  auto* registry = extensions::ExtensionRegistry::Get(profile_);
  auto* action_mgr = extensions::ExtensionActionManager::Get(profile_);
  if (!registry || !action_mgr) {
    return out;
  }

  const int tab_id =
      active_contents
          ? sessions::SessionTabHelper::IdForTab(active_contents).id()
          : extensions::ExtensionAction::kDefaultTabId;
  const bool is_otr = profile_->IsOffTheRecord();

  std::vector<ExtensionActionMeta> raw;
  raw.reserve(model_->action_ids().size());
  for (const std::string& id : model_->action_ids()) {
    const extensions::Extension* ext =
        registry->enabled_extensions().GetByID(id);
    extensions::ExtensionAction* action =
        ext ? action_mgr->GetExtensionAction(*ext) : nullptr;
    if (!action) {
      continue;
    }
    ExtensionActionMeta meta;
    meta.id = id;
    meta.name = ext->name();
    meta.tooltip = action->GetTitle(tab_id);
    if (meta.tooltip.empty()) {
      meta.tooltip = meta.name;
    }
    meta.badge_text = action->GetDisplayBadgeText(tab_id);
    meta.pinned = model_->IsActionPinned(id);
    meta.can_pin = CanToggleExtensionPin(is_otr, model_->IsActionForcePinned(id));
    meta.enabled = IsActionEnabled(ext, action, active_contents, tab_id);
    meta.has_popup = action->GetPopupUrl(tab_id).is_valid();
    raw.push_back(std::move(meta));

    if (auto it = icon_entries_.find(id); it != icon_entries_.end()) {
      const std::string icon_key = FormatWindowExtensionIconKey(window_id_, id);
      gfx::Image img = it->second->GetIcon(tab_id);
      if (!img.IsEmpty()) {
        SkBitmap bmp = ExtractBestFaviconBitmap(img);
        const uint32_t gen_id = bmp.getGenerationID();
        const bool cached = IsFaviconHostCached(icon_scope_key_, icon_key);
        if (!bmp.drawsNothing() &&
            it->second->ShouldEncodeFor(tab_id, gen_id, bmp.width(),
                                        bmp.height(), cached)) {
          if (PushFaviconBitmapIfChanged(icon_scope_key_, icon_key, bmp,
                                         /*source_key=*/0,
                                         /*overwrite_existing=*/true,
                                         /*allow_resolution_downgrade=*/true,
                                         /*persist_to_disk=*/false) &&
              any_icon_pushed) {
            *any_icon_pushed = true;
          }
          it->second->MarkEncoded(tab_id, gen_id, bmp.width(), bmp.height());
        }
      }
    }
  }

  for (const auto& item :
       OrderExtensionActions(raw, model_->pinned_action_ids())) {
    base::DictValue d;
    d.Set("id", item.id);
    d.Set("name", item.name);
    d.Set("tooltip", item.tooltip);
    d.Set("badgeText", item.badge_text);
    d.Set("pinned", item.pinned);
    d.Set("canPin", item.can_pin);
    d.Set("enabled", item.enabled);
    d.Set("hasPopup", item.has_popup);
    d.Set("iconKey", FormatWindowExtensionIconKey(window_id_, item.id));
    out.Append(std::move(d));
  }
  return out;
}

void ZanExtensionsBridge::CloseActivePopup(views::View* anchor_view) {
  active_popup_ext_id_.clear();
  ++active_popup_seq_;
  if (!anchor_view) {
    return;
  }
  if (views::BubbleDialogDelegate* existing =
          views::BubbleDialogDelegate::GetAnchoredDialog(
              views::BubbleAnchor(anchor_view))) {
    if (views::Widget* w = existing->GetWidget()) {
      w->Close();
    }
  }
}

bool ZanExtensionsBridge::TriggerAction(BrowserWindowInterface* browser,
                                        const std::string& extension_id,
                                        views::View* anchor_view) {
  if (!browser || !profile_ || !model_ || extension_id.empty() || !anchor_view ||
      browser->GetProfile() != profile_ ||
      !model_->action_ids().contains(extension_id)) {
    return false;
  }
  if (views::BubbleDialogDelegate* existing =
          views::BubbleDialogDelegate::GetAnchoredDialog(
              views::BubbleAnchor(anchor_view))) {
    const bool same = (active_popup_ext_id_ == extension_id);
    active_popup_ext_id_.clear();
    ++active_popup_seq_;
    if (views::Widget* w = existing->GetWidget()) {
      w->Close();
    }
    if (same) {
      return true;
    }
  }

  auto* registry = extensions::ExtensionRegistry::Get(profile_);
  auto* action_mgr = extensions::ExtensionActionManager::Get(profile_);
  const extensions::Extension* ext =
      registry ? registry->enabled_extensions().GetByID(extension_id) : nullptr;
  extensions::ExtensionAction* action =
      (ext && action_mgr) ? action_mgr->GetExtensionAction(*ext) : nullptr;
  TabStripModel* tsm = browser->GetTabStripModel();
  content::WebContents* active_wc = tsm ? tsm->GetActiveWebContents() : nullptr;
  if (IsEmptyPlaceholderTab(active_wc)) {
    active_wc = nullptr;
  }
  if (!action || !active_wc) {
    return false;
  }
  const int tab_id = sessions::SessionTabHelper::IdForTab(active_wc).id();
  if (!IsActionEnabled(ext, action, active_wc, tab_id)) {
    return false;
  }
  auto* runner =
      extensions::ExtensionActionRunner::GetForWebContents(active_wc);
  if (!runner) {
    return false;
  }
  const extensions::ExtensionAction::ShowAction show_action =
      runner->RunAction(ext, /*grant_tab_permissions=*/true);
  if (show_action ==
      extensions::ExtensionAction::ShowAction::kToggleSidePanel) {
    extensions::side_panel_util::ToggleExtensionSidePanel(browser, ext->id());
    NotifyChanged();
    return true;
  }
  if (show_action != extensions::ExtensionAction::ShowAction::kShowPopup) {
    NotifyChanged();
    return true;
  }

  const GURL popup_url = action->GetPopupUrl(tab_id);
  if (!popup_url.is_valid()) {
    return false;
  }
  std::unique_ptr<extensions::ExtensionViewHost> host =
      extensions::ExtensionViewHostFactory::CreatePopupHost(*ext, popup_url,
                                                            browser);
  if (!host) {
    return false;
  }

  active_popup_ext_id_ = extension_id;
  const uint64_t show_seq = ++active_popup_seq_;
  ExtensionPopup::ShowPopup(
      browser, std::move(host), views::BubbleAnchor(anchor_view),
      views::BubbleBorder::TOP_LEFT, PopupShowAction::kShow,
      base::BindOnce(
          [](base::WeakPtr<ZanExtensionsBridge> self, uint64_t seq,
             extensions::ExtensionHost* popup_host) {
            if (!self || self->active_popup_seq_ != seq) {
              return;
            }
            if (!popup_host) {
              self->active_popup_ext_id_.clear();
            }
          },
          weak_factory_.GetWeakPtr(), show_seq));
  if (views::BubbleDialogDelegate* bubble =
          views::BubbleDialogDelegate::GetAnchoredDialog(
              views::BubbleAnchor(anchor_view))) {
    StyleExtensionPopupBubble(bubble);
  }
  return true;
}

bool ZanExtensionsBridge::SetPinned(const std::string& extension_id,
                                    bool pinned) {
  if (!profile_ || !model_ || extension_id.empty() ||
      !model_->action_ids().contains(extension_id) ||
      !CanToggleExtensionPin(profile_->IsOffTheRecord(),
                             model_->IsActionForcePinned(extension_id))) {
    return false;
  }
  if (model_->IsActionPinned(extension_id) == pinned) {
    return true;
  }
  model_->SetActionVisibility(extension_id, pinned);
  return true;
}

void ZanExtensionsBridge::OnToolbarActionAdded(
    const ToolbarActionsModel::ActionId& /*id*/) {
  EnsureIconFactories();
  NotifyChanged();
}

void ZanExtensionsBridge::OnToolbarActionRemoved(
    const ToolbarActionsModel::ActionId& id) {
  icon_entries_.erase(id);
  if (active_popup_ext_id_ == id) {
    active_popup_ext_id_.clear();
    ++active_popup_seq_;
  }
  NotifyChanged();
}

void ZanExtensionsBridge::OnToolbarActionUpdated(
    const ToolbarActionsModel::ActionId& id) {
  if (auto it = icon_entries_.find(id); it != icon_entries_.end()) {
    it->second->InvalidateIconCache();
  }
  NotifyChanged();
}

void ZanExtensionsBridge::OnToolbarModelInitialized() {
  EnsureIconFactories();
  NotifyChanged();
}

void ZanExtensionsBridge::OnToolbarPinnedActionsChanged() {
  NotifyChanged();
}

void ZanExtensionsBridge::OnToolbarActionsModelShutdown() {
  Reset();
}

void ZanExtensionsBridge::OnProfileWillBeDestroyed(Profile* /*profile*/) {
  Reset();
}

void ZanExtensionsBridge::NotifyChanged() {
  if (on_changed_) {
    on_changed_.Run();
  }
}

void ZanExtensionsBridge::OnIconFactoryUpdated(
    const std::string& /*extension_id*/) {
  NotifyChanged();
}

}  // namespace zan
