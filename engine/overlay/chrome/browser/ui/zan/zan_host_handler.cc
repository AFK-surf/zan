#include "chrome/browser/ui/zan/zan_host_handler.h"

#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/autocomplete/autocomplete_classifier_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_window.h"
#include "chrome/browser/profiles/profiles_state.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/zan/zan_atc.h"
#include "chrome/browser/ui/zan/zan_data_bridge.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_extensions_bridge.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_page_bridge.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_shell_tag.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "chrome/browser/ui/zan/zan_window_bridge.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "chrome/common/chrome_constants.h"
#include "chrome/common/pref_names.h"
#include "components/blocked_content/popup_blocker_tab_helper.h"
#include "components/omnibox/browser/autocomplete_classifier.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/prefs/pref_service.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "components/tabs/public/tab_interface.h"
#include "components/version_info/version_info.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "third_party/metrics_proto/omnibox_event.pb.h"
#include "ui/base/mojom/window_open_disposition.mojom.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"

namespace zan {

namespace {

struct ResolvedNavigation {
  GURL url;
  ui::PageTransition transition = ui::PAGE_TRANSITION_TYPED;
};

ResolvedNavigation ResolveNavigationUrl(Profile* profile,
                                        const std::string& raw) {
  std::string trimmed;
  base::TrimWhitespaceASCII(raw, base::TRIM_ALL, &trimmed);
  if (trimmed.empty()) {
    return {GURL("chrome://newtab/"), ui::PAGE_TRANSITION_TYPED};
  }
  if (profile) {
    if (AutocompleteClassifier* classifier =
            AutocompleteClassifierFactory::GetForProfile(profile)) {
      AutocompleteMatch match;
      classifier->Classify(base::UTF8ToUTF16(trimmed),
                           /*in_keyword_mode=*/false,
                           /*allow_exact_keyword_match=*/true,
                           metrics::OmniboxEventProto::OTHER, &match,
                           /*alternate_nav_url=*/nullptr);
      if (match.destination_url.is_valid()) {
        return {match.destination_url, match.transition};
      }
    }
  }
  GURL parsed(trimmed);
  if (parsed.is_valid() && parsed.has_scheme()) {
    return {parsed, ui::PAGE_TRANSITION_TYPED};
  }
  if (trimmed.find(' ') == std::string::npos &&
      trimmed.find('.') != std::string::npos) {
    return {GURL("https://" + trimmed), ui::PAGE_TRANSITION_TYPED};
  }
  return {GURL("https://www.google.com/search?q=" + trimmed),
          ui::PAGE_TRANSITION_GENERATED};
}

int ResolveAllowedCommand(const std::string& command) {
  if (command == "back") return IDC_BACK;
  if (command == "forward") return IDC_FORWARD;
  if (command == "reload") return IDC_RELOAD;
  if (command == "newTab") return IDC_NEW_TAB;
  if (command == "closeTab") return IDC_CLOSE_TAB;
  if (command == "restoreTab") return IDC_RESTORE_TAB;
  if (command == "toggleDevTools") return IDC_DEV_TOOLS;
  if (command == "openExtensions") return IDC_MANAGE_EXTENSIONS;
  if (command == "openSettings") return IDC_OPTIONS;
  if (command == "openDownloads") return IDC_SHOW_DOWNLOADS;
  if (command == "openBookmarks") return IDC_SHOW_BOOKMARK_MANAGER;
  if (command == "openHistory") return IDC_SHOW_HISTORY;
  if (command == "find") return IDC_FIND;
  return 0;
}

base::DictValue SerializeProfileEntry(const ProfileAttributesEntry* entry,
                                      const base::FilePath& current_path) {
  base::DictValue dict;
  const std::string id = entry->GetPath().BaseName().AsUTF8Unsafe();
  dict.Set("id", id);
  dict.Set("name", base::UTF16ToUTF8(entry->GetName()));
  dict.Set("active", entry->GetPath() == current_path);
  dict.Set("isDefault", id == chrome::kInitialProfile);
  return dict;
}

base::DictValue SerializeCurrentProfile(Profile* profile) {
  base::DictValue dict;
  if (!profile) {
    dict.Set("id", chrome::kInitialProfile);
    dict.Set("name", chrome::kInitialProfile);
    dict.Set("active", true);
    dict.Set("isDefault", true);
    dict.Set("isOffTheRecord", false);
    dict.Set("isIncognito", false);
    dict.Set("isGuest", false);
    return dict;
  }
  const base::FilePath current_path = profile->GetPath();
  if (ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr) {
    ProfileAttributesEntry* entry =
        pm->GetProfileAttributesStorage().GetProfileAttributesWithPath(current_path);
    if (entry) {
      dict = SerializeProfileEntry(entry, current_path);
      dict.Set("isOffTheRecord", profile->IsOffTheRecord());
      dict.Set("isIncognito", profile->IsIncognitoProfile());
      dict.Set("isGuest", profile->IsGuestSession());
      return dict;
    }
  }
  const std::string id = current_path.BaseName().AsUTF8Unsafe();
  dict.Set("id", id);
  dict.Set("name", id);
  dict.Set("active", true);
  dict.Set("isDefault", id == chrome::kInitialProfile);
  dict.Set("isOffTheRecord", profile->IsOffTheRecord());
  dict.Set("isIncognito", profile->IsIncognitoProfile());
  dict.Set("isGuest", profile->IsGuestSession());
  return dict;
}

ProfileAttributesEntry* FindProfileEntryById(ProfileManager* pm,
                                             const std::string& id) {
  if (!pm || id.empty()) {
    return nullptr;
  }
  for (ProfileAttributesEntry* entry :
       pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
    if (entry && entry->GetPath().BaseName().AsUTF8Unsafe() == id) {
      return entry;
    }
  }
  return nullptr;
}

BrowserWindowInterface* ResolveActiveMemberOrHost(
    BrowserWindowInterface* host) {
  if (!host) {
    return nullptr;
  }
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(host)) {
      if (BrowserWindowInterface* member = group->active_member()) {
        return member;
      }
    }
  }
  return host;
}

}  // namespace

ZanHostHandler::ZanHostHandler(ZanShellWebContentsTag* tag) : tag_(tag) {
  data_bridge_ = std::make_unique<ZanDataBridge>(base::BindRepeating(
      [](base::WeakPtr<ZanHostHandler> self, base::ListValue list) {
        if (self) {
          self->EmitEvent("downloads", base::Value(std::move(list)));
        }
      },
      weak_factory_.GetWeakPtr()));
}

ZanHostHandler::~ZanHostHandler() {
  StopObserving();
}

void ZanHostHandler::ResetActiveTabObservers() {
  Observe(nullptr);
  popup_blocker_observation_.Reset();
  app_banner_observation_.Reset();
  will_discard_subscription_ = {};
}

void ZanHostHandler::StopObserving() {
  ResetActiveTabObservers();
  pip_observation_.Reset();
  extensions_.reset();
  if (observed_model_) {
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
  if (data_bridge_) {
    data_bridge_->StopObservingDownloads();
  }
  peek_state_subscription_ = {};
  overlay_request_subscription_ = {};
  shared_store_subscription_ = {};
  window_group_subscription_ = {};
  atc_routed_subscription_ = {};
}

void ZanHostHandler::RebindActiveTabStripObserver() {
  BrowserWindowInterface* active =
      tag_ ? ResolveActiveMemberOrHost(tag_->browser()) : nullptr;
  TabStripModel* next_model = active ? active->GetTabStripModel() : nullptr;
  if (observed_model_ == next_model) {
    return;
  }
  ResetActiveTabObservers();
  if (observed_model_) {
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
  if (next_model) {
    observed_model_ = next_model;
    observed_model_->AddObserver(this);
    UpdateActiveTabObservers();
  }
}

void ZanHostHandler::UpdateActiveTabObservers() {
  ResetActiveTabObservers();
  if (!observed_model_) {
    return;
  }
  const int active_index = observed_model_->active_index();
  if (active_index < 0 || active_index >= observed_model_->count()) {
    return;
  }
  tabs::TabInterface* active_tab = observed_model_->GetTabAtIndex(active_index);
  if (!active_tab) {
    return;
  }
  content::WebContents* active_wc = active_tab->GetContents();
  if (!active_wc) {
    return;
  }
  Observe(active_wc);
  will_discard_subscription_ =
      active_tab->RegisterWillDiscardContents(base::BindRepeating(
          &ZanHostHandler::OnActiveTabWillDiscardContents,
          base::Unretained(this)));
  if (auto* helper =
          blocked_content::PopupBlockerTabHelper::FromWebContents(active_wc);
      helper && helper->manager()) {
    popup_blocker_observation_.Observe(helper->manager());
  }
  if (auto* banner_mgr =
          webapps::AppBannerManager::FromWebContents(active_wc)) {
    app_banner_observation_.Observe(banner_mgr);
  }
}

void ZanHostHandler::OnActiveTabWillDiscardContents(
    tabs::TabInterface* tab,
    content::WebContents* old_contents,
    content::WebContents* new_contents) {
  // Detach observers tied to the outgoing WebContents/TabFeatures before
  // discard tears down AppBannerManagerDesktop or PopupBlockerTabHelper.
  // OnTabStripModelChanged(kReplaced) will re-attach if the tab remains active.
  Observe(nullptr);
  popup_blocker_observation_.Reset();
  app_banner_observation_.Reset();
}

void ZanHostHandler::WebContentsDestroyed() {
  ResetActiveTabObservers();
}

void ZanHostHandler::BlockedUrlAdded(int32_t id, const GURL& url) {
  PushSnapshot();
}

void ZanHostHandler::OnUrlListManagerDestroying(
    blocked_content::UrlListManager* manager) {
  popup_blocker_observation_.Reset();
}

void ZanHostHandler::OnInstallableWebAppStatusUpdated(
    webapps::InstallableWebAppCheckResult result,
    base::optional_ref<const webapps::WebAppBannerData> data) {
  PushSnapshot();
}

void ZanHostHandler::OnInstall() {
  PushSnapshot();
}

void ZanHostHandler::OnEnterPictureInPicture() {
  PushSnapshot();
}

void ZanHostHandler::OnExitPictureInPicture() {
  PushSnapshot();
}

void ZanHostHandler::SubscribeToNativeSurfaces() {
  if (!tag_) {
    return;
  }
  if (ZanPeekWidget* peek = tag_->peek()) {
    peek_state_subscription_ =
        peek->RegisterStateChangedCallback(base::BindRepeating(
            &ZanHostHandler::PushSnapshot, base::Unretained(this)));
  }
  ZanOverlayWidget* overlay = tag_->overlay();
  if (overlay && tag_->surface() == ZanShellSurface::kOverlay) {
    overlay_request_subscription_ =
        overlay->RegisterRequestCallback(base::BindRepeating(
            &ZanHostHandler::EmitOverlayRequest, base::Unretained(this)));
    // Replay an open request that arrived while this page was (re)loading.
    if (std::optional<base::DictValue> pending =
            overlay->TakePendingRequest()) {
      EmitOverlayRequest(base::Value(std::move(*pending)));
    }
  }
  if (tag_->browser() && tag_->browser()->GetProfile() &&
      !tag_->browser()->GetProfile()->IsOffTheRecord() &&
      !tag_->browser()->GetProfile()->IsGuestSession()) {
    shared_store_subscription_ =
        ZanSharedStore::GetInstance()->RegisterChangeCallback(
            base::BindRepeating(&ZanHostHandler::EmitSharedStateChange,
                                base::Unretained(this)));
  }
}

void ZanHostHandler::EmitOverlayRequest(const base::Value& request) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  CallJavascriptFunction("window.__zanEmit", base::Value("overlay"),
                         request.Clone());
}

void ZanHostHandler::EmitSharedStateChange(uintptr_t origin_id,
                                           const base::DictValue& payload) {
  if (!IsJavascriptAllowed() ||
      origin_id == reinterpret_cast<uintptr_t>(this)) {
    return;
  }
  CallJavascriptFunction("window.__zanEmit", base::Value("sharedState"),
                         base::Value(payload.Clone()));
}

void ZanHostHandler::EmitAtcSpaceRouted(const std::string& space_id,
                                        int tab_id,
                                        bool activate_space) {
  if (!IsJavascriptAllowed() || !tag_ ||
      tag_->surface() != ZanShellSurface::kSidebar || space_id.empty()) {
    return;
  }
  base::DictValue payload;
  payload.Set("spaceId", space_id);
  payload.Set("tabId", tab_id);
  payload.Set("windowId", tag_->window_id());
  payload.Set("activateSpace", activate_space);
  CallJavascriptFunction("window.__zanEmit", base::Value("atcSpaceRouted"),
                         base::Value(std::move(payload)));
}

void ZanHostHandler::RegisterMessages() {
  web_ui()->RegisterMessageCallback(
      "zan.invoke", base::BindRepeating(&ZanHostHandler::HandleInvoke,
                                        base::Unretained(this)));
}

void ZanHostHandler::OnJavascriptAllowed() {
  StopObserving();
  if (tag_ && tag_->browser()) {
    BrowserWindowInterface* host_browser = tag_->browser();
    BrowserWindowInterface* active_browser =
        ResolveActiveMemberOrHost(host_browser);
    RebindActiveTabStripObserver();
    if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
      window_group_subscription_ = mgr->RegisterActiveProfileChangedCallback(
          base::BindRepeating(
              [](base::WeakPtr<ZanHostHandler> self,
                 BrowserWindowInterface* host, Profile* /*active_profile*/) {
                if (!self || !self->tag_ || self->tag_->browser() != host) {
                  return;
                }
                self->RebindActiveTabStripObserver();
                if (BrowserWindowInterface* active =
                        ResolveActiveMemberOrHost(host)) {
                  self->extensions_ = std::make_unique<ZanExtensionsBridge>(
                      active,
                      base::BindRepeating(&ZanHostHandler::PushExtensions,
                                          self->weak_factory_.GetWeakPtr()));
                  if (self->tag_->surface() == ZanShellSurface::kSidebar &&
                      self->data_bridge_) {
                    self->data_bridge_->StopObservingDownloads();
                    self->data_bridge_->StartObservingDownloads(
                        active->GetProfile());
                  }
                }
                self->PushSnapshot();
              },
              weak_factory_.GetWeakPtr()));
    }
    if (tag_->surface() == ZanShellSurface::kSidebar) {
      if (auto* atc = ZanAtcRouter::GetInstance()) {
        atc_routed_subscription_ = atc->RegisterSpaceRoutedCallback(
            base::BindRepeating(
                [](base::WeakPtr<ZanHostHandler> self,
                   BrowserWindowInterface* host, const std::string& space_id,
                   const std::string& /*profile_id*/, int tab_id,
                   bool activate_space) {
                  if (!self || !self->tag_ || self->tag_->browser() != host) {
                    return;
                  }
                  self->EmitAtcSpaceRouted(space_id, tab_id, activate_space);
                },
                weak_factory_.GetWeakPtr()));
        if (auto pending = atc->TakePendingRoutedSpace(host_browser)) {
          EmitAtcSpaceRouted(pending->space_id, pending->tab_id,
                             pending->activate_space);
        }
      }
    }
    if (auto* pip_mgr = PictureInPictureWindowManager::GetInstance()) {
      pip_observation_.Observe(pip_mgr);
    }
    if (active_browser) {
      extensions_ = std::make_unique<ZanExtensionsBridge>(
          active_browser,
          base::BindRepeating(&ZanHostHandler::PushExtensions,
                              weak_factory_.GetWeakPtr()));
      if (tag_->surface() == ZanShellSurface::kSidebar && data_bridge_) {
        data_bridge_->StartObservingDownloads(active_browser->GetProfile());
      }
    }
  }
  SubscribeToNativeSurfaces();
}

void ZanHostHandler::OnJavascriptDisallowed() {
  StopObserving();
}

void ZanHostHandler::OnTabStripModelDestroyed(TabStripModel* tab_strip_model) {
  ResetActiveTabObservers();
  if (observed_model_ == tab_strip_model) {
    observed_model_ = nullptr;
  }
}

void ZanHostHandler::OnTabWillBeRemoved(tabs::TabInterface* tab, int index) {
  if (!tab) {
    return;
  }
  // TabStripModel::RemoveTabFromIndexImpl calls DestroyTabFeatures() — which
  // destroys AppBannerManagerDesktop (an ObserverList with check_empty=true) —
  // BEFORE OnTabStripModelChanged and BEFORE WebContentsDestroyed. Reset our
  // active-tab observations eagerly before TabFeatures tear down.
  content::WebContents* tab_wc = tab->GetContents();
  if (!tab_wc) {
    return;
  }
  bool matches_observed = (tab_wc == web_contents());
  if (!matches_observed && app_banner_observation_.IsObserving()) {
    if (auto* banner_mgr = webapps::AppBannerManager::FromWebContents(tab_wc);
        banner_mgr && app_banner_observation_.IsObservingSource(banner_mgr)) {
      matches_observed = true;
    }
  }
  if (matches_observed) {
    ResetActiveTabObservers();
  }
}

void ZanHostHandler::OnTabStripModelChanged(
    TabStripModel* tab_strip_model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  if (selection.active_tab_changed() ||
      change.type() == TabStripModelChange::kReplaced ||
      change.type() == TabStripModelChange::kRemoved) {
    UpdateActiveTabObservers();
  }
  PushSnapshot();
  if (extensions_ && selection.active_tab_changed()) {
    extensions_->NotifyActiveTabChanged();
  }
}

void ZanHostHandler::OnTabChangedAt(tabs::TabInterface* tab,
                                    TabChangeType change_type) {
  PushSnapshot();
  // Navigations reset per-tab badges/icons; refresh for the visible tab only.
  if (extensions_ && tab && tab->IsActivated()) {
    extensions_->NotifyActiveTabChanged();
  }
}

void ZanHostHandler::OnTabPinnedStateChanged(tabs::TabInterface* tab,
                                             int index) {
  PushSnapshot();
}

void ZanHostHandler::OnSplitTabChanged(const SplitTabChange& change) {
  PushSnapshot();
}

void ZanHostHandler::Resolve(int request_id, base::Value result) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  CallJavascriptFunction("window.__zanResolve", base::Value(request_id),
                         base::Value(true), result);
}

void ZanHostHandler::Reject(int request_id, const std::string& message) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  CallJavascriptFunction("window.__zanResolve", base::Value(request_id),
                         base::Value(false), base::Value(message));
}

void ZanHostHandler::EmitEvent(const std::string& type, base::Value payload) {
  if (!tag_ || !IsJavascriptAllowed()) {
    return;
  }
  CallJavascriptFunction("window.__zanEmit", base::Value(type), payload);
}

std::optional<int> ZanHostHandler::FindTabIndexById(int tab_id) const {
  BrowserWindowInterface* browser =
      tag_ ? ResolveActiveMemberOrHost(tag_->browser()) : nullptr;
  if (!browser) {
    return std::nullopt;
  }
  TabStripModel* model = browser->GetTabStripModel();
  if (!model) {
    return std::nullopt;
  }
  for (int i = 0; i < model->count(); ++i) {
    tabs::TabInterface* tab = model->GetTabAtIndex(i);
    if (tab && static_cast<int>(tab->GetHandle().raw_value()) == tab_id) {
      return i;
    }
  }
  return std::nullopt;
}

content::WebContents* ZanHostHandler::ResolveTargetWebContents(
    const base::DictValue& params) const {
  BrowserWindowInterface* browser =
      tag_ ? ResolveActiveMemberOrHost(tag_->browser()) : nullptr;
  if (!browser) {
    return nullptr;
  }
  TabStripModel* model = browser->GetTabStripModel();
  if (!model) {
    return nullptr;
  }
  int idx = model->active_index();
  std::optional<int> id = params.FindInt("tabId");
  if (!id) {
    id = params.FindInt("id");
  }
  if (id) {
    auto found = FindTabIndexById(*id);
    if (!found) {
      return nullptr;
    }
    idx = *found;
  }
  return (idx >= 0 && idx < model->count()) ? model->GetWebContentsAt(idx)
                                            : nullptr;
}

base::DictValue ZanHostHandler::BuildSnapshot() {
  base::DictValue snap;
  snap.Set("revision", static_cast<int>(++revision_));
  BrowserWindowInterface* browser =
      tag_ ? ResolveActiveMemberOrHost(tag_->browser()) : nullptr;
  Profile* current_profile = browser ? browser->GetProfile() : nullptr;
  snap.Set("profile", SerializeCurrentProfile(current_profile));

  base::DictValue win_info;
  win_info.Set("id", browser ? base::NumberToString(browser->GetSessionID().id())
                             : std::string());
  BrowserWindowInterface* host_browser = tag_ ? tag_->browser() : nullptr;
  BrowserView* host_bv =
      host_browser ? BrowserView::GetBrowserViewForBrowser(host_browser)
                   : nullptr;
  win_info.Set("topToolbarVisible",
               host_bv ? host_bv->IsToolbarVisible()
                       : !IsTopToolbarHiddenForBrowser(host_browser));
  win_info.Set("incognito",
               current_profile && current_profile->IsIncognitoProfile());
  win_info.Set("guest", current_profile && current_profile->IsGuestSession());
  win_info.Set("pwaInstallable", CanInstallPwa(browser));
  win_info.Set("autoPipMode", GetAutoPipMode(current_profile));
  snap.Set("window", std::move(win_info));

  base::DictValue sidebar;
  if (tag_ && tag_->state_controller()) {
    sidebar.Set("collapsed", tag_->state_controller()->IsCollapsed());
    sidebar.Set("width", tag_->state_controller()->GetUncollapsedWidth());
  } else {
    sidebar.Set("collapsed", false);
    sidebar.Set("width", 240);
  }
  sidebar.Set("expandOnHover",
              current_profile && current_profile->GetPrefs()
                  ? current_profile->GetPrefs()->GetBoolean(
                        prefs::kVerticalTabsExpandOnHoverEnabled)
                  : true);
  base::DictValue caption_inset;
  caption_inset.Set("top", tag_ ? tag_->top_caption_inset() : 0);
  caption_inset.Set("left", tag_ ? tag_->leading_caption_inset() : 0);
  sidebar.Set("captionInset", std::move(caption_inset));
  snap.Set("sidebar", std::move(sidebar));

  base::ListValue tabs_list;
  int active_tab_id = -1;
  if (TabStripModel* model = browser ? browser->GetTabStripModel() : nullptr) {
    const int active_index = model->active_index();
    for (int i = 0; i < model->count(); ++i) {
      tabs::TabInterface* tab = model->GetTabAtIndex(i);
      content::WebContents* wc = model->GetWebContentsAt(i);
      if (!tab || !wc) {
        continue;
      }
      const int id = static_cast<int>(tab->GetHandle().raw_value());
      const bool active = (i == active_index);
      if (active) {
        active_tab_id = id;
      }
      base::DictValue entry;
      entry.Set("id", id);
      entry.Set("index", i);
      entry.Set("title", base::UTF16ToUTF8(wc->GetTitle()));
      entry.Set("url", wc->GetLastCommittedURL().spec());
      entry.Set("pinned", model->IsTabPinned(i));
      entry.Set("active", active);
      entry.Set("loading", wc->IsLoading());
      if (auto split = model->GetSplitForTab(i); split.has_value()) {
        entry.Set("splitId", split->ToString());
      } else {
        entry.Set("splitId", base::Value());
      }
      PopulateTabMeta(wc, entry);
      tabs_list.Append(std::move(entry));
    }
  }
  snap.Set("activeTabId", active_tab_id);
  snap.Set("tabs", std::move(tabs_list));
  if (ZanPeekWidget* peek = tag_ ? tag_->peek() : nullptr) {
    snap.Set("peek", peek->SerializeState());
  }
  return snap;
}

void ZanHostHandler::PushSnapshot() {
  if (!IsJavascriptAllowed()) {
    return;
  }
  CallJavascriptFunction("window.__zanEmit", base::Value("snapshot"),
                         base::Value(BuildSnapshot()));
}

void ZanHostHandler::PushExtensions() {
  if (!IsJavascriptAllowed() || !extensions_) {
    return;
  }
  CallJavascriptFunction("window.__zanEmit", base::Value("extensions"),
                         base::Value(extensions_->ListActions()));
}

bool ZanHostHandler::HandleExtensionsInvoke(int request_id,
                                            const std::string& method,
                                            const base::DictValue& params) {
  if (method != "listExtensions" && method != "triggerExtensionAction" &&
      method != "setExtensionPinned" && method != "openExtensionsPage") {
    return false;
  }
  if (!extensions_) {
    Reject(request_id, "extensions_unavailable");
    return true;
  }
  if (method == "listExtensions") {
    Resolve(request_id, base::Value(extensions_->ListActions()));
    return true;
  }
  if (method == "openExtensionsPage") {
    extensions_->OpenExtensionsPage();
    Resolve(request_id, base::Value(true));
    return true;
  }
  const std::string* id = params.FindString("id");
  if (!id || id->empty()) {
    Reject(request_id, "missing_extension_id");
    return true;
  }
  std::string error;
  if (method == "triggerExtensionAction") {
    // ExecuteUserAction() grants activeTab, so require a real gesture verified
    // in the browser process. Consume (not just check) it so one click cannot
    // be replayed into several triggers.
    content::RenderFrameHost* rfh = web_ui()->GetRenderFrameHost();
    if (!rfh || !rfh->ConsumeTransientUserActivation()) {
      Reject(request_id, "user_gesture_required");
      return true;
    }
    const bool toolbar_was_hidden =
        tag_ && tag_->browser() &&
        IsTopToolbarHiddenForBrowser(tag_->browser());
    error = extensions_->TriggerAction(*id);
    if (error.empty() && toolbar_was_hidden && tag_ && tag_->browser() &&
        !IsTopToolbarHiddenForBrowser(tag_->browser())) {
      PushSnapshot();
    }
  } else {
    auto pinned = params.FindBool("pinned");
    if (!pinned) {
      Reject(request_id, "invalid_extension_pin");
      return true;
    }
    error = extensions_->SetPinned(*id, *pinned);
  }
  if (!error.empty()) {
    Reject(request_id, error);
    return true;
  }
  Resolve(request_id, base::Value(true));
  return true;
}

void ZanHostHandler::HandleInvoke(const base::ListValue& args) {
  if (args.size() < 2 || !args[0].is_int() || !args[1].is_string()) {
    return;
  }
  AllowJavascript();
  const int request_id = args[0].GetInt();
  const std::string& method = args[1].GetString();
  const base::DictValue empty_params;
  const base::DictValue& params =
      (args.size() >= 3 && args[2].is_dict()) ? args[2].GetDict() : empty_params;

  if (!tag_ || !tag_->browser()) {
    Reject(request_id, "host_unavailable");
    return;
  }
  BrowserWindowInterface* host_browser = tag_->browser();
  BrowserWindowInterface* browser = ResolveActiveMemberOrHost(host_browser);
  TabStripModel* model = browser ? browser->GetTabStripModel() : nullptr;
  if (!model) {
    Reject(request_id, "host_unavailable");
    return;
  }

  if (method == "connect") {
    base::DictValue info;
    info.Set("hostProtocol", kZanHostProtocolVersion);
    info.Set("chromiumVersion", std::string(version_info::GetVersionNumber()));
    info.Set("shellDir", GetShellDir().AsUTF8Unsafe());
    base::ListValue caps;
    for (const char* cap :
         {"tabs", "split", "splitControls", "pin", "navigate", "omnibox",
          "commands", "sidebar", "sidebarControls", "reload", "profiles",
          "extensions", "tabMeta", "shortcuts", "globalShortcuts",
          "browserData", "downloadControls", "popupBlocker", "navHistory",
          "nativePages", "pagePrimitives", "windowControls", "tabTearOff",
          "pwaInstall", "pipControls"}) {
      caps.Append(cap);
    }
    if (browser->GetProfile() && !browser->GetProfile()->IsOffTheRecord() &&
        !browser->GetProfile()->IsGuestSession()) {
      caps.Append("sharedStore");
    }
    if (tag_->overlay()) {
      caps.Append("overlay");
    }
    if (tag_->peek()) {
      caps.Append("peek");
    }
    info.Set("capabilities", std::move(caps));
    if (!tag_->window_id().empty()) {
      info.Set("windowId", tag_->window_id());
    }
    Resolve(request_id, base::Value(std::move(info)));
    return;
  }

  if (method == "getSnapshot") {
    Resolve(request_id, base::Value(BuildSnapshot()));
    return;
  }

  if (method == "activateTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(*id) : std::nullopt;
    if (!idx) {
      Reject(request_id, "tab_not_found");
      return;
    }
    model->ActivateTabAt(*idx);
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "createTab") {
    const std::string* url = params.FindString("url");
    if (url && !url->empty()) {
      chrome::AddTabAt(browser,
                       ResolveNavigationUrl(browser->GetProfile(), *url).url,
                       -1, true);
    } else {
      ScopedBypassShortcutIntercept bypass;
      chrome::ExecuteCommand(browser, IDC_NEW_TAB);
    }
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "closeTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(*id) : std::nullopt;
    if (!idx) {
      Reject(request_id, "tab_not_found");
      return;
    }
    model->CloseWebContentsAt(
        *idx, TabCloseTypes::CLOSE_USER_GESTURE |
                  TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "moveTab") {
    auto id = params.FindInt("id");
    auto to_index = params.FindInt("toIndex");
    auto idx = id ? FindTabIndexById(*id) : std::nullopt;
    if (!idx || !to_index || *to_index < 0 || *to_index >= model->count()) {
      Reject(request_id, "invalid_move");
      return;
    }
    model->MoveWebContentsAt(*idx, *to_index, false);
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "setTabPinned") {
    auto id = params.FindInt("id");
    auto pinned = params.FindBool("pinned");
    auto idx = id ? FindTabIndexById(*id) : std::nullopt;
    if (!idx || !pinned) {
      Reject(request_id, "invalid_pin");
      return;
    }
    model->SetTabPinned(*idx, *pinned);
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "toggleSplit") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(*id) : std::nullopt;
    if (!idx) {
      Reject(request_id, "tab_not_found");
      return;
    }
    if (auto split = model->GetSplitForTab(*idx); split.has_value()) {
      model->RemoveSplit(*split);
      Resolve(request_id, base::Value(true));
      return;
    }
    int active = model->active_index();
    if (active < 0 || active >= model->count()) {
      Reject(request_id, "cannot_split");
      return;
    }
    // TabStripModel::AddToSplitImpl enforces CHECK(!tab->IsSplit()) on both
    // members. Refuse cleanly if the active tab is already part of a split.
    if (model->GetSplitForTab(active).has_value()) {
      Reject(request_id, "active_tab_already_split");
      return;
    }
    int partner = *idx;
    if (partner == active) {
      partner = TabStripModel::kNoTab;
      if (active + 1 < model->count() &&
          !model->GetSplitForTab(active + 1).has_value()) {
        partner = active + 1;
      } else if (active - 1 >= 0 &&
                 !model->GetSplitForTab(active - 1).has_value()) {
        partner = active - 1;
      } else {
        content::WebContents* created = chrome::AddAndReturnTabAt(
            browser, GURL("chrome://newtab/"), -1, false);
        active = model->active_index();
        partner = created ? model->GetIndexOfWebContents(created)
                          : TabStripModel::kNoTab;
      }
    }
    if (active >= 0 && active < model->count() && partner >= 0 &&
        partner < model->count() && partner != active &&
        !model->GetSplitForTab(active).has_value() &&
        !model->GetSplitForTab(partner).has_value()) {
      model->AddToNewSplit({partner}, split_tabs::SplitTabVisualData(),
                           split_tabs::SplitTabCreatedSource::kToolbarButton);
      Resolve(request_id, base::Value(true));
      return;
    }
    Reject(request_id, "cannot_split");
    return;
  }

  if (method == "navigate") {
    const std::string* raw_url = params.FindString("url");
    if (!raw_url) {
      Reject(request_id, "missing_url");
      return;
    }
    int idx = model->active_index();
    if (auto id = params.FindInt("id")) {
      if (auto found = FindTabIndexById(*id)) {
        idx = *found;
      }
    }
    content::WebContents* wc =
        (idx >= 0 && idx < model->count()) ? model->GetWebContentsAt(idx)
                                           : nullptr;
    if (!wc) {
      Reject(request_id, "tab_not_found");
      return;
    }
    const ResolvedNavigation nav =
        ResolveNavigationUrl(browser->GetProfile(), *raw_url);
    wc->GetController().LoadURL(nav.url, content::Referrer(), nav.transition,
                                std::string());
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "executeCommand") {
    const std::string* cmd = params.FindString("command");
    const int idc = cmd ? ResolveAllowedCommand(*cmd) : 0;
    if (idc == 0) {
      Reject(request_id, "command_not_allowed");
      return;
    }
    ScopedBypassShortcutIntercept bypass;
    chrome::ExecuteCommand(browser, idc);
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "setSidebarCollapsed") {
    auto collapsed = params.FindBool("collapsed");
    if (!collapsed || !tag_->state_controller()) {
      Reject(request_id, "invalid_sidebar_state");
      return;
    }
    tag_->state_controller()->RequestCollapse(*collapsed);
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "setSidebarWidth") {
    auto width = params.FindInt("width");
    if (!width || !tag_->state_controller()) {
      Reject(request_id, "invalid_sidebar_width");
      return;
    }
    const int clamped = std::clamp(*width, 180, 420);
    if (!tag_->state_controller()->IsCollapsed() && tag_->shell_view() &&
        tag_->shell_view()->ResizeSidebarToWidth(clamped)) {
      // OnResize updates both target_collapse_state_.uncollapsed_width and
      // state_controller_->SetUncollapsedWidth(...) and triggers layout.
    } else {
      tag_->state_controller()->SetUncollapsedWidth(clamped);
    }
    PushSnapshot();
    Resolve(request_id,
            base::Value(tag_->state_controller()->GetUncollapsedWidth()));
    return;
  }

  if (method == "setSidebarExpandOnHover") {
    auto enabled = params.FindBool("enabled");
    if (!enabled || !tag_->state_controller()) {
      Reject(request_id, "invalid_sidebar_hover");
      return;
    }
    tag_->state_controller()->SetExpandOnHoverEnabled(*enabled);
    PushSnapshot();
    Resolve(request_id, base::Value(*enabled));
    return;
  }

  if (method == "swapSplitPanes") {
    int idx = model->active_index();
    if (auto id = params.FindInt("id")) {
      if (auto found = FindTabIndexById(*id)) {
        idx = *found;
      } else {
        Reject(request_id, "tab_not_found");
        return;
      }
    }
    if (idx < 0 || idx >= model->count()) {
      Reject(request_id, "tab_not_found");
      return;
    }
    auto split = model->GetSplitForTab(idx);
    if (!split.has_value()) {
      Reject(request_id, "not_in_split");
      return;
    }
    model->ReverseTabsInSplit(*split);
    PushSnapshot();
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "setSplitRatio") {
    auto ratio = params.FindDouble("ratio");
    if (!ratio) {
      Reject(request_id, "invalid_split_ratio");
      return;
    }
    int idx = model->active_index();
    if (auto id = params.FindInt("id")) {
      if (auto found = FindTabIndexById(*id)) {
        idx = *found;
      } else {
        Reject(request_id, "tab_not_found");
        return;
      }
    }
    if (idx < 0 || idx >= model->count()) {
      Reject(request_id, "tab_not_found");
      return;
    }
    auto split = model->GetSplitForTab(idx);
    if (!split.has_value()) {
      Reject(request_id, "not_in_split");
      return;
    }
    const double clamped = std::clamp(*ratio, 0.2, 0.8);
    model->UpdateSplitRatio(*split, clamped);
    Resolve(request_id, base::Value(clamped));
    return;
  }

  if (method == "setDisabledGlobalShortcuts") {
    const base::ListValue* actions = params.FindList("actions");
    if (!actions) {
      Reject(request_id, "invalid_shortcuts");
      return;
    }
    static constexpr const char* kAllowed[] = {
        "command_palette", "focus_location", "new_tab", "search_tabs",
        "toggle_sidebar"};
    std::set<std::string> disabled;
    for (const base::Value& v : *actions) {
      if (!v.is_string()) continue;
      const std::string& name = v.GetString();
      for (const char* allowed : kAllowed) {
        if (name == allowed) {
          disabled.insert(name);
          break;
        }
      }
    }
    SetDisabledShortcutsForBrowser(browser, std::move(disabled));
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "openOverlay") {
    ZanOverlayWidget* overlay = tag_->overlay();
    const std::string* kind = params.FindString("kind");
    if (!overlay) {
      Reject(request_id, "overlay_unavailable");
      return;
    }
    if (!kind || *kind != "cmdk") {
      Reject(request_id, "invalid_overlay_request");
      return;
    }
    base::DictValue request;
    request.Set("kind", "cmdk");
    for (const char* key : {"intent", "scope", "initialQuery", "targetWindowId"}) {
      if (const std::string* value = params.FindString(key)) {
        request.Set(key, *value);
      }
    }
    if (!request.FindString("targetWindowId") && !tag_->window_id().empty()) {
      request.Set("targetWindowId", tag_->window_id());
    }
    if (!overlay->Show(std::move(request))) {
      Reject(request_id, "overlay_unavailable");
      return;
    }
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "closeOverlay") {
    ZanOverlayWidget* overlay = tag_->overlay();
    // Resolve before hiding: hiding emits the reset event to this very page
    // when it is the overlay surface.
    Resolve(request_id, base::Value(overlay && overlay->IsShowing()));
    if (overlay) {
      overlay->Hide();
    }
    return;
  }

  if (method == "openPeek") {
    ZanPeekWidget* peek = tag_->peek();
    const std::string* raw_url = params.FindString("url");
    if (!peek) {
      Reject(request_id, "peek_unavailable");
      return;
    }
    const GURL url = raw_url ? GURL(*raw_url) : GURL();
    if (!ZanPeekWidget::IsAllowedUrl(url)) {
      Reject(request_id, "peek_url_not_allowed");
      return;
    }
    if (!peek->Open(url)) {
      Reject(request_id, "peek_unavailable");
      return;
    }
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "closePeek") {
    ZanPeekWidget* peek = tag_->peek();
    Resolve(request_id, base::Value(peek && peek->RequestClose()));
    return;
  }

  if (method == "promotePeekToTab") {
    ZanPeekWidget* peek = tag_->peek();
    if (!peek || !peek->IsOpen()) {
      Reject(request_id, "peek_not_open");
      return;
    }
    Resolve(request_id, base::Value(peek->PromoteToTab()));
    return;
  }

  if (method == "openPeekInSplit") {
    ZanPeekWidget* peek = tag_->peek();
    if (!peek || !peek->IsOpen()) {
      Reject(request_id, "peek_not_open");
      return;
    }
    switch (peek->PromoteToSplit()) {
      case ZanPeekWidget::PromoteResult::kOk:
        Resolve(request_id, base::Value(true));
        return;
      case ZanPeekWidget::PromoteResult::kNotOpen:
        Reject(request_id, "peek_not_open");
        return;
      case ZanPeekWidget::PromoteResult::kNoActiveTab:
        Reject(request_id, "tab_not_found");
        return;
      case ZanPeekWidget::PromoteResult::kActiveTabAlreadySplit:
        Reject(request_id, "active_tab_already_split");
        return;
    }
    return;
  }

  if (method == "reloadShell") {
    Resolve(request_id, base::Value(true));
    web_ui()->GetWebContents()->GetController().Reload(
        content::ReloadType::BYPASSING_CACHE, false);
    return;
  }

  if (method == "listProfiles") {
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    base::ListValue list;
    const base::FilePath current_path =
        browser->GetProfile() ? browser->GetProfile()->GetPath()
                              : base::FilePath();
    if (pm) {
      for (ProfileAttributesEntry* entry :
           pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
        if (!entry || entry->IsOmitted()) {
          continue;
        }
        list.Append(SerializeProfileEntry(entry, current_path));
      }
    } else {
      list.Append(SerializeCurrentProfile(browser->GetProfile()));
    }
    Resolve(request_id, base::Value(std::move(list)));
    return;
  }

  if (method == "createProfile") {
    if (!profiles::IsProfileCreationAllowed()) {
      Reject(request_id, "profile_creation_disallowed");
      return;
    }
    const std::string* raw_name = params.FindString("name");
    std::string name = raw_name ? *raw_name : "";
    if (name.empty()) {
      Reject(request_id, "missing_profile_name");
      return;
    }
    if (!g_browser_process || !g_browser_process->profile_manager()) {
      Reject(request_id, "profile_manager_unavailable");
      return;
    }
    ProfileManager::CreateMultiProfileAsync(
        base::UTF8ToUTF16(name), /*icon_index=*/0, /*is_hidden=*/false,
        base::BindOnce(
            [](base::WeakPtr<ZanHostHandler> self, int req_id,
               Profile* created) {
              if (!self) {
                return;
              }
              if (!created) {
                self->Reject(req_id, "create_profile_failed");
                return;
              }
              base::DictValue info = SerializeCurrentProfile(created);
              info.Set("active", false);
              self->Resolve(req_id, base::Value(std::move(info)));
            },
            weak_factory_.GetWeakPtr(), request_id));
    return;
  }

  if (method == "renameProfile") {
    const std::string* id = params.FindString("id");
    const std::string* name = params.FindString("name");
    if (!id || !name || name->empty()) {
      Reject(request_id, "invalid_profile_rename");
      return;
    }
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    ProfileAttributesEntry* entry = FindProfileEntryById(pm, *id);
    if (!entry) {
      Reject(request_id, "profile_not_found");
      return;
    }
    entry->SetLocalProfileName(base::UTF8ToUTF16(*name),
                               /*is_default_name=*/false);
    PushSnapshot();
    Resolve(request_id, base::Value(true));
    return;
  }

  if (method == "switchProfile") {
    const std::string* id = params.FindString("id");
    if (!id || id->empty()) {
      Reject(request_id, "missing_profile_id");
      return;
    }
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    ProfileAttributesEntry* entry = FindProfileEntryById(pm, *id);
    if (!entry) {
      Reject(request_id, "profile_not_found");
      return;
    }
    profiles::SwitchToProfile(
        entry->GetPath(), /*always_create=*/false,
        base::BindOnce(
            [](base::WeakPtr<ZanHostHandler> self, int req_id,
               BrowserWindowInterface* switched) {
              if (!self) {
                return;
              }
              self->Resolve(req_id, base::Value(switched != nullptr));
            },
            weak_factory_.GetWeakPtr(), request_id));
    return;
  }

  if (method == "readSharedState" || method == "writeGlobalState" ||
      method == "writeProfileState" || method == "deleteProfileState") {
    Profile* prof = browser->GetProfile();
    if (!prof || prof->IsOffTheRecord() || prof->IsGuestSession()) {
      Reject(request_id, "off_the_record_disallowed");
      return;
    }
    const std::string host_pid = prof->GetPath().BaseName().AsUTF8Unsafe();
    if (method == "readSharedState") {
      const std::string* requested = params.FindString("profileId");
      const std::string target_pid =
          (requested && !requested->empty()) ? *requested : host_pid;
      ZanSharedStore::GetInstance()->ReadState(
          target_pid,
          base::BindOnce(
              [](base::WeakPtr<ZanHostHandler> self, int req_id,
                 base::DictValue state) {
                if (!self) {
                  return;
                }
                self->Resolve(req_id, base::Value(std::move(state)));
              },
              weak_factory_.GetWeakPtr(), request_id));
      return;
    }

    auto make_write_cb = [&](int req_id) {
      return base::BindOnce(
          [](base::WeakPtr<ZanHostHandler> self, int rid, bool ok,
             uint64_t ver, std::string err, base::DictValue applied_patch) {
            if (!self) {
              return;
            }
            if (!ok) {
              self->Reject(rid, err.empty() ? "shared_store_write_failed" : err);
              return;
            }
            base::DictValue res;
            res.Set("ok", true);
            res.Set("version", static_cast<double>(ver));
            if (!applied_patch.empty()) {
              res.Set("data", std::move(applied_patch));
            }
            self->Resolve(rid, base::Value(std::move(res)));
          },
          weak_factory_.GetWeakPtr(), req_id);
    };

    if (method == "writeGlobalState") {
      const base::DictValue* data = params.FindDict("data");
      if (!data) {
        Reject(request_id, "missing_global_data");
        return;
      }
      ZanSharedStore::GetInstance()->WriteGlobal(
          data->Clone(), reinterpret_cast<uintptr_t>(this),
          make_write_cb(request_id));
      return;
    }

    if (method == "writeProfileState") {
      const std::string* id = params.FindString("profileId");
      const base::DictValue* data = params.FindDict("data");
      if (!id || !ZanSharedStore::IsSafeProfileId(*id) || !data) {
        Reject(request_id, "invalid_profile_state_args");
        return;
      }
      ZanSharedStore::GetInstance()->WriteProfile(
          *id, data->Clone(), reinterpret_cast<uintptr_t>(this),
          make_write_cb(request_id));
      return;
    }

    const std::string* id = params.FindString("profileId");
    if (!id || !ZanSharedStore::IsSafeProfileId(*id)) {
      Reject(request_id, "invalid_profile_id");
      return;
    }
    ZanSharedStore::GetInstance()->DeleteProfile(
        *id, reinterpret_cast<uintptr_t>(this), make_write_cb(request_id));
    return;
  }

  if (method == "showProfileInWindow" || method == "closeProfileMember" ||
      method == "windowGroupState") {
    Profile* host_profile = host_browser->GetProfile();
    if (!host_profile || host_profile->IsOffTheRecord() ||
        host_profile->IsGuestSession()) {
      Reject(request_id, "off_the_record_disallowed");
      return;
    }

    if (method == "showProfileInWindow") {
      const std::string* id = params.FindString("id");
      if (!id || id->empty()) {
        Reject(request_id, "missing_profile_id");
        return;
      }
      const std::string* raw_url = params.FindString("url");
      GURL initial_url =
          (raw_url && !raw_url->empty())
              ? ResolveNavigationUrl(host_profile, *raw_url).url
              : GURL();
      ProfileManager* pm =
          g_browser_process ? g_browser_process->profile_manager() : nullptr;
      ProfileAttributesEntry* entry = FindProfileEntryById(pm, *id);
      if (!entry) {
        Reject(request_id, "profile_not_found");
        return;
      }
      const uint64_t seq = ++show_profile_seq_;
      pm->LoadProfileByPath(
          entry->GetPath(), /*incognito=*/false,
          base::BindOnce(
              [](base::WeakPtr<ZanHostHandler> self, int req_id, uint64_t seq,
                 GURL url, Profile* loaded) {
                if (!self || !self->tag_ || !self->tag_->browser()) {
                  return;
                }
                if (seq != self->show_profile_seq_) {
                  // Superseded by a newer profile switch request.
                  self->Resolve(req_id, base::Value(false));
                  return;
                }
                if (!loaded) {
                  self->Reject(req_id, "profile_load_failed");
                  return;
                }
                ZanWindowGroup* group =
                    ZanWindowGroupManager::GetInstance()->GetOrCreateGroup(
                        self->tag_->browser());
                const bool ok = group && group->ShowProfile(loaded, url);
                self->Resolve(req_id, base::Value(ok));
              },
              weak_factory_.GetWeakPtr(), request_id, seq,
              std::move(initial_url)));
      return;
    }

    if (method == "closeProfileMember") {
      const std::string* id = params.FindString("id");
      if (!id || id->empty()) {
        Reject(request_id, "missing_profile_id");
        return;
      }
      ProfileManager* pm =
          g_browser_process ? g_browser_process->profile_manager() : nullptr;
      ProfileAttributesEntry* entry = FindProfileEntryById(pm, *id);
      Profile* loaded =
          entry ? pm->GetProfileByPath(entry->GetPath()) : nullptr;
      ZanWindowGroup* group =
          ZanWindowGroupManager::GetInstance()->GetGroupForHost(host_browser);
      const bool ok = group && loaded && group->CloseProfileMember(loaded);
      Resolve(request_id, base::Value(ok));
      return;
    }

    ZanWindowGroup* group =
        ZanWindowGroupManager::GetInstance()->GetGroupForHost(host_browser);
    if (!group) {
      base::DictValue d;
      d.Set("hostProfileId", host_profile->GetPath().BaseName().AsUTF8Unsafe());
      d.Set("activeProfileId",
            host_profile->GetPath().BaseName().AsUTF8Unsafe());
      d.Set("members", base::ListValue());
      Resolve(request_id, base::Value(std::move(d)));
      return;
    }
    Resolve(request_id, base::Value(group->BuildDebugState()));
    return;
  }

  if (HandleExtensionsInvoke(request_id, method, params)) {
    return;
  }

  if (HandlePrimitivesInvoke(request_id, method, params)) {
    return;
  }

  Reject(request_id, "unknown_method:" + method);
}

bool ZanHostHandler::HandlePrimitivesInvoke(int request_id,
                                            const std::string& method,
                                            const base::DictValue& params) {
  BrowserWindowInterface* browser =
      tag_ ? ResolveActiveMemberOrHost(tag_->browser()) : nullptr;
  TabStripModel* model = browser ? browser->GetTabStripModel() : nullptr;
  Profile* profile = browser ? browser->GetProfile() : nullptr;
  if (!browser || !model || !profile) {
    return false;
  }

  if (method == "setTabMuted") {
    auto muted = params.FindBool("muted");
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!muted || !wc) {
      Reject(request_id, "invalid_mute_args");
      return true;
    }
    SetTabMuted(wc, *muted);
    PushSnapshot();
    Resolve(request_id, base::Value(true));
    return true;
  }

  if (method == "setTabZoom") {
    auto percent = params.FindInt("percent");
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!percent || !wc) {
      Reject(request_id, "invalid_zoom_args");
      return true;
    }
    bool ok = SetTabZoom(wc, *percent);
    PushSnapshot();
    Resolve(request_id, base::Value(ok));
    return true;
  }

  if (method == "duplicateTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(*id)
                  : std::optional<int>(model->active_index());
    if (!idx || *idx < 0 || *idx >= model->count()) {
      Reject(request_id, "tab_not_found");
      return true;
    }
    Resolve(request_id, base::Value(DuplicateTabAtIndex(browser, *idx)));
    return true;
  }

  if (method == "discardTab") {
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!wc) {
      Reject(request_id, "tab_not_found");
      return true;
    }
    bool ok = DiscardTabContents(wc);
    PushSnapshot();
    Resolve(request_id, base::Value(ok));
    return true;
  }

  if (method == "queryHistory") {
    const std::string* q = params.FindString("query");
    int limit = params.FindInt("limit").value_or(50);
    data_bridge_->QueryHistory(
        profile, q ? *q : std::string(), limit,
        base::BindOnce(
            [](base::WeakPtr<ZanHostHandler> self, int req_id,
               base::ListValue rows) {
              if (self) {
                self->Resolve(req_id, base::Value(std::move(rows)));
              }
            },
            weak_factory_.GetWeakPtr(), request_id));
    return true;
  }

  if (method == "listBookmarks") {
    Resolve(request_id, base::Value(data_bridge_->ListBookmarks(profile)));
    return true;
  }

  if (method == "toggleBookmark") {
    const std::string* url = params.FindString("url");
    if (!url || url->empty()) {
      Reject(request_id, "missing_url");
      return true;
    }
    const std::string* title = params.FindString("title");
    const std::string* folder = params.FindString("folder");
    Resolve(request_id,
            base::Value(data_bridge_->ToggleBookmark(
                profile, *url, title ? *title : std::string(),
                folder ? *folder : std::string())));
    return true;
  }

  if (method == "removeBookmark") {
    const std::string* id = params.FindString("id");
    if (!id || id->empty()) {
      Reject(request_id, "missing_bookmark_id");
      return true;
    }
    Resolve(request_id, base::Value(data_bridge_->RemoveBookmark(profile, *id)));
    return true;
  }

  if (method == "listDownloads") {
    Resolve(request_id, base::Value(data_bridge_->ListDownloads(profile)));
    return true;
  }

  if (method == "openDownload") {
    content::RenderFrameHost* rfh = web_ui()->GetRenderFrameHost();
    if (!rfh || !rfh->ConsumeTransientUserActivation()) {
      Reject(request_id, "user_gesture_required");
      return true;
    }
    auto id = params.FindInt("id");
    if (!id || *id < 0) {
      Reject(request_id, "invalid_download_id");
      return true;
    }
    Resolve(request_id, base::Value(data_bridge_->OpenDownload(
                            profile, static_cast<uint32_t>(*id))));
    return true;
  }

  if (method == "showDownloadInFolder") {
    auto id = params.FindInt("id");
    if (!id || *id < 0) {
      Reject(request_id, "invalid_download_id");
      return true;
    }
    Resolve(request_id, base::Value(data_bridge_->ShowDownloadInFolder(
                            profile, static_cast<uint32_t>(*id))));
    return true;
  }

  if (method == "cancelDownload") {
    auto id = params.FindInt("id");
    if (!id || *id < 0) {
      Reject(request_id, "invalid_download_id");
      return true;
    }
    Resolve(request_id, base::Value(data_bridge_->CancelDownload(
                            profile, static_cast<uint32_t>(*id))));
    return true;
  }

  if (method == "pauseDownload") {
    auto id = params.FindInt("id");
    if (!id || *id < 0) {
      Reject(request_id, "invalid_download_id");
      return true;
    }
    Resolve(request_id, base::Value(data_bridge_->PauseDownload(
                            profile, static_cast<uint32_t>(*id))));
    return true;
  }

  if (method == "resumeDownload") {
    auto id = params.FindInt("id");
    if (!id || *id < 0) {
      Reject(request_id, "invalid_download_id");
      return true;
    }
    Resolve(request_id, base::Value(data_bridge_->ResumeDownload(
                            profile, static_cast<uint32_t>(*id))));
    return true;
  }

  if (method == "listBlockedPopups") {
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!wc) {
      Reject(request_id, "tab_not_found");
      return true;
    }
    base::ListValue out;
    if (auto* helper =
            blocked_content::PopupBlockerTabHelper::FromWebContents(wc)) {
      for (const auto& [popup_id, popup_url] :
           helper->GetBlockedPopupRequests()) {
        base::DictValue item;
        item.Set("id", popup_id);
        item.Set("url", popup_url.spec());
        out.Append(std::move(item));
      }
    }
    Resolve(request_id, base::Value(std::move(out)));
    return true;
  }

  if (method == "allowBlockedPopup") {
    content::RenderFrameHost* rfh = web_ui()->GetRenderFrameHost();
    if (!rfh || !rfh->ConsumeTransientUserActivation()) {
      Reject(request_id, "user_gesture_required");
      return true;
    }
    content::WebContents* wc = ResolveTargetWebContents(params);
    auto popup_id = params.FindInt("popupId");
    if (!wc || !popup_id) {
      Reject(request_id, "invalid_popup_request");
      return true;
    }
    auto* helper = blocked_content::PopupBlockerTabHelper::FromWebContents(wc);
    if (!helper) {
      Reject(request_id, "popup_helper_unavailable");
      return true;
    }
    const auto requests = helper->GetBlockedPopupRequests();
    if (!requests.contains(*popup_id)) {
      Reject(request_id, "popup_not_found");
      return true;
    }
    helper->ShowBlockedPopup(
        *popup_id, ui::mojom::WindowOpenDisposition::kNewForegroundTab);
    PushSnapshot();
    Resolve(request_id, base::Value(true));
    return true;
  }

  if (method == "listNavHistory") {
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!wc) {
      Reject(request_id, "tab_not_found");
      return true;
    }
    auto& nav = wc->GetController();
    const int count = nav.GetEntryCount();
    const int current = nav.GetCurrentEntryIndex();
    const int start = std::max(0, current - 15);
    const int end = std::min(count - 1, current + 15);
    base::ListValue entries;
    for (int i = start; i <= end; ++i) {
      if (content::NavigationEntry* entry = nav.GetEntryAtIndex(i)) {
        base::DictValue item;
        item.Set("index", i);
        item.Set("title", base::UTF16ToUTF8(entry->GetTitleForDisplay()));
        item.Set("url", entry->GetVirtualURL().spec());
        entries.Append(std::move(item));
      }
    }
    base::DictValue out;
    out.Set("currentIndex", current);
    out.Set("entries", std::move(entries));
    Resolve(request_id, base::Value(std::move(out)));
    return true;
  }

  if (method == "goToNavIndex") {
    content::WebContents* wc = ResolveTargetWebContents(params);
    auto index = params.FindInt("index");
    if (!wc || !index) {
      Reject(request_id, "invalid_nav_index");
      return true;
    }
    auto& nav = wc->GetController();
    if (*index < 0 || *index >= nav.GetEntryCount()) {
      Reject(request_id, "nav_index_out_of_range");
      return true;
    }
    nav.GoToIndex(*index);
    Resolve(request_id, base::Value(true));
    return true;
  }

  if (method == "listRecentlyClosed") {
    int limit = params.FindInt("limit").value_or(25);
    Resolve(request_id,
            base::Value(data_bridge_->ListRecentlyClosed(profile, limit)));
    return true;
  }

  if (method == "restoreClosedTab") {
    auto session_id = params.FindInt("sessionId");
    if (!session_id) {
      Reject(request_id, "missing_session_id");
      return true;
    }
    Resolve(request_id,
            base::Value(data_bridge_->RestoreClosedTab(browser, *session_id)));
    return true;
  }

  auto make_page_cb = [this, request_id]() -> PageResultCallback {
    return base::BindOnce(
        [](base::WeakPtr<ZanHostHandler> self, int req_id, bool ok,
           base::Value val) {
          if (!self) {
            return;
          }
          if (ok) {
            self->Resolve(req_id, std::move(val));
          } else {
            self->Reject(req_id,
                         val.is_string() ? val.GetString() : "page_error");
          }
        },
        weak_factory_.GetWeakPtr(), request_id);
  };

  if (method == "injectStyle") {
    const std::string* css = params.FindString("css");
    const std::string* key = params.FindString("key");
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!css || !key || key->empty() || !wc) {
      Reject(request_id, "invalid_style_args");
      return true;
    }
    InjectStyle(wc, *css, *key, make_page_cb());
    return true;
  }

  if (method == "removeStyle") {
    const std::string* key = params.FindString("key");
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!key || key->empty() || !wc) {
      Reject(request_id, "invalid_style_args");
      return true;
    }
    RemoveStyle(wc, *key, make_page_cb());
    return true;
  }

  if (method == "extractReadableText") {
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!wc) {
      Reject(request_id, "tab_not_found");
      return true;
    }
    ExtractReadableText(wc, make_page_cb());
    return true;
  }

  if (method == "captureVisibleTab") {
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!wc) {
      Reject(request_id, "tab_not_found");
      return true;
    }
    if (wc != model->GetActiveWebContents()) {
      Reject(request_id, "tab_not_active");
      return true;
    }
    CaptureVisibleTab(profile, wc, make_page_cb());
    return true;
  }

  if (method == "setTopToolbarVisible") {
    auto visible = params.FindBool("visible");
    if (!visible) {
      Reject(request_id, "missing_visible");
      return true;
    }
    if (extensions_) {
      extensions_->CancelTemporaryToolbarReveal();
    }
    BrowserWindowInterface* host_browser = tag_ ? tag_->browser() : nullptr;
    bool ok = host_browser && SetTopToolbarVisible(host_browser, *visible);
    PushSnapshot();
    Resolve(request_id, base::Value(ok));
    return true;
  }

  if (method == "setWindowThemeColor") {
    const std::string* rgb = params.FindString("rgbHex");
    bool ok = SetWindowThemeColor(profile, rgb ? *rgb : std::string());
    Resolve(request_id, base::Value(ok));
    return true;
  }

  if (method == "getSiteSecurityInfo") {
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!wc) {
      Reject(request_id, "tab_not_found");
      return true;
    }
    Resolve(request_id, base::Value(GetSiteSecurityInfo(wc)));
    return true;
  }

  if (method == "openPageInfo") {
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!wc) {
      Reject(request_id, "tab_not_found");
      return true;
    }
    Resolve(request_id, base::Value(OpenPageInfo(browser, wc)));
    return true;
  }

  if (method == "openLittleArc") {
    const std::string* url = params.FindString("url");
    Resolve(request_id,
            base::Value(OpenLittleArc(profile, url ? *url : std::string())));
    return true;
  }

  if (method == "promoteWindowToMain") {
    const std::string* src_id = params.FindString("sourceWindowId");
    Resolve(request_id,
            base::Value(PromoteWindowToMain(
                browser, src_id ? *src_id : std::string())));
    return true;
  }

  if (method == "newWindow") {
    const std::string* prof_id = params.FindString("profileId");
    OpenNewWindow(
        profile, prof_id ? *prof_id : std::string(),
        base::BindOnce(
            [](base::WeakPtr<ZanHostHandler> self, int req_id, bool ok) {
              if (self) {
                self->Resolve(req_id, base::Value(ok));
              }
            },
            weak_factory_.GetWeakPtr(), request_id));
    return true;
  }

  if (method == "listWindows") {
    Resolve(request_id, base::Value(ListWindows(browser)));
    return true;
  }

  if (method == "moveTabToWindow") {
    auto tab_id = params.FindInt("tabId");
    const std::string* target_id = params.FindString("targetWindowId");
    if (!tab_id || !target_id || target_id->empty()) {
      Reject(request_id, "invalid_move_window_args");
      return true;
    }
    Resolve(request_id,
            base::Value(MoveTabToWindow(browser, *tab_id, *target_id)));
    return true;
  }

  if (method == "detachTabToNewWindow") {
    auto tab_id = params.FindInt("tabId");
    if (!tab_id) {
      tab_id = params.FindInt("id");
    }
    if (!tab_id) {
      Reject(request_id, "invalid_detach_args");
      return true;
    }
    Resolve(request_id, base::Value(DetachTabToNewWindow(browser, *tab_id)));
    return true;
  }

  if (method == "installPwa") {
    content::RenderFrameHost* rfh = web_ui()->GetRenderFrameHost();
    if (!rfh || !rfh->ConsumeTransientUserActivation()) {
      Reject(request_id, "user_gesture_required");
      return true;
    }
    Resolve(request_id, base::Value(InstallPwa(browser)));
    return true;
  }

  if (method == "toggleTabPictureInPicture") {
    content::RenderFrameHost* rfh = web_ui()->GetRenderFrameHost();
    if (!rfh || !rfh->ConsumeTransientUserActivation()) {
      Reject(request_id, "user_gesture_required");
      return true;
    }
    content::WebContents* wc = ResolveTargetWebContents(params);
    if (!wc) {
      Reject(request_id, "tab_not_found");
      return true;
    }
    bool ok = ToggleTabPictureInPicture(wc);
    PushSnapshot();
    Resolve(request_id, base::Value(ok));
    return true;
  }

  if (method == "setAutoPipMode") {
    const std::string* mode = params.FindString("mode");
    if (!mode || !SetAutoPipMode(profile, *mode)) {
      Reject(request_id, "invalid_auto_pip_mode");
      return true;
    }
    PushSnapshot();
    Resolve(request_id, base::Value(true));
    return true;
  }

  return false;
}

}  // namespace zan
