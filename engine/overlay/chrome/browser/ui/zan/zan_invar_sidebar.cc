#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

#include <cmath>
#include <utility>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/autocomplete/autocomplete_classifier_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "chrome/browser/ui/zan/zan_window_bridge.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "components/omnibox/browser/autocomplete_classifier.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "third_party/metrics_proto/omnibox_event.pb.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkRegion.h"
#include "ui/base/page_transition_types.h"
#include "ui/views/controls/native/native_view_host.h"
#include "url/gurl.h"

namespace zan {

namespace {

struct ResolvedNav {
  GURL url;
  ui::PageTransition transition = ui::PAGE_TRANSITION_TYPED;
};

ResolvedNav ResolveNavUrl(Profile* profile, const std::string& raw) {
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

int ResolveCommandId(const std::string& command) {
  if (command == "back") return IDC_BACK;
  if (command == "forward") return IDC_FORWARD;
  if (command == "reload") return IDC_RELOAD;
  if (command == "newTab") return IDC_NEW_TAB;
  if (command == "closeTab") return IDC_CLOSE_TAB;
  if (command == "restoreTab") return IDC_RESTORE_TAB;
  if (command == "toggleDevTools") return IDC_DEV_TOOLS;
  if (command == "openSettings") return IDC_OPTIONS;
  if (command == "openDownloads") return IDC_SHOW_DOWNLOADS;
  if (command == "openBookmarks") return IDC_SHOW_BOOKMARK_MANAGER;
  if (command == "openHistory") return IDC_SHOW_HISTORY;
  if (command == "find") return IDC_FIND;
  return 0;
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

std::string ProfileIdFor(Profile* profile) {
  if (!profile) {
    return std::string();
  }
  return profile->GetPath().BaseName().AsUTF8Unsafe();
}

std::string EffectiveSpaceProfileId(const base::DictValue& sp) {
  if (const std::string* pid = sp.FindString("profileId");
      pid && !pid->empty()) {
    return *pid;
  }
  return "Default";
}

}  // namespace

// static
const ZanInvarHostVtable& ZanInvarSidebar::GetHostVtable() {
  static constexpr ZanInvarHostVtable kVtable = {
      sizeof(ZanInvarHostVtable),
      0u,
      &ZanInvarSidebar::OnInvokeJsonThunk,
      &ZanInvarSidebar::OnSetDragRectsThunk,
      &ZanInvarSidebar::OnUnhandledKeyThunk,
  };
  return kVtable;
}

ZanInvarSidebar::ZanInvarSidebar(
    ZanShellView* shell_view,
    BrowserWindowInterface* browser,
    tabs::VerticalTabStripStateController* state_controller,
    views::NativeViewHost* host_view,
    std::string window_id)
    : shell_view_(shell_view),
      browser_(browser),
      state_controller_(state_controller),
      host_view_(host_view),
      window_id_(std::move(window_id)) {}

ZanInvarSidebar::~ZanInvarSidebar() {
  if (observed_model_) {
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
  window_group_subscription_ = {};
  shared_store_subscription_ = {};
  DetachSurface();
}

BrowserWindowInterface* ZanInvarSidebar::GetActiveBrowser() const {
  if (!browser_) {
    return nullptr;
  }
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      if (BrowserWindowInterface* member = group->active_member()) {
        return member;
      }
    }
  }
  return browser_;
}

std::string ZanInvarSidebar::GetActiveProfileId() const {
  BrowserWindowInterface* active = GetActiveBrowser();
  if (!active) {
    return std::string();
  }
  return ProfileIdFor(active->GetProfile());
}

void ZanInvarSidebar::RebindActiveTabStripObserver() {
  BrowserWindowInterface* active = GetActiveBrowser();
  TabStripModel* next_model = active ? active->GetTabStripModel() : nullptr;
  if (observed_model_ == next_model) {
    return;
  }
  if (observed_model_) {
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
  if (next_model) {
    observed_model_ = next_model;
    observed_model_->AddObserver(this);
  }
}

void ZanInvarSidebar::RefreshSharedStoreState() {
  BrowserWindowInterface* active = GetActiveBrowser();
  Profile* prof = active ? active->GetProfile() : nullptr;
  if (!prof || prof->IsOffTheRecord() || prof->IsGuestSession()) {
    cached_favorites_.clear();
    cached_favorites_profile_id_.clear();
    return;
  }
  const std::string pid = ProfileIdFor(prof);
  if (pid.empty() || !ZanSharedStore::IsSafeProfileId(pid)) {
    return;
  }
  auto* store = ZanSharedStore::GetInstance();
  if (!store) {
    return;
  }
  const uint64_t seq = ++shared_read_seq_;
  store->ReadState(
      pid, base::BindOnce(&ZanInvarSidebar::OnSharedStoreRead,
                          weak_factory_.GetWeakPtr(), seq, pid));
}

void ZanInvarSidebar::OnSharedStoreRead(uint64_t seq,
                                        std::string profile_id,
                                        base::DictValue state) {
  if (seq != shared_read_seq_) {
    return;
  }
  if (const base::DictValue* global = state.FindDict("global")) {
    if (const base::ListValue* spaces = global->FindList("spaces")) {
      cached_spaces_ = spaces->Clone();
    } else {
      cached_spaces_.clear();
    }
  }
  // Only apply favorites if this read still matches the active Profile so
  // switching Profiles never flashes stale Favorites from the old Profile.
  if (profile_id == GetActiveProfileId()) {
    cached_favorites_profile_id_ = profile_id;
    if (const base::DictValue* prof = state.FindDict("profile")) {
      if (const base::ListValue* favs = prof->FindList("favorites")) {
        cached_favorites_ = favs->Clone();
      } else {
        cached_favorites_.clear();
      }
    } else {
      cached_favorites_.clear();
    }
  }
  ReconcileActiveSpaceId();
  PushSnapshot();
}

void ZanInvarSidebar::ReconcileActiveSpaceId() {
  const std::string active_pid = GetActiveProfileId();
  if (active_pid.empty()) {
    return;
  }
  std::string first_matching;
  bool current_matches = false;
  for (const base::Value& item : cached_spaces_) {
    const base::DictValue* sp = item.GetIfDict();
    if (!sp) {
      continue;
    }
    const std::string* sid = sp->FindString("id");
    if (!sid || sid->empty()) {
      continue;
    }
    if (EffectiveSpaceProfileId(*sp) == active_pid) {
      if (first_matching.empty()) {
        first_matching = *sid;
      }
      if (*sid == active_space_id_) {
        current_matches = true;
      }
    }
  }
  if (!current_matches) {
    active_space_id_ = first_matching;
  }
}

void ZanInvarSidebar::OnActiveProfileChanged(BrowserWindowInterface* host,
                                             Profile* /*active_profile*/) {
  if (host != browser_) {
    return;
  }
  RebindActiveTabStripObserver();
  // Clear cached favorites from previous Profile immediately until the new
  // Profile's ZanSharedStore read resolves, preventing cross-Profile bleed.
  if (cached_favorites_profile_id_ != GetActiveProfileId()) {
    cached_favorites_.clear();
    cached_favorites_profile_id_.clear();
  }
  ReconcileActiveSpaceId();
  RefreshSharedStoreState();
  PushSnapshot();
}

bool ZanInvarSidebar::Init() {
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (!loader->EnsureLoaded()) {
    return false;
  }

  constexpr char kKind[] = "sidebar";
  surface_id_ = loader->attach()(kKind, sizeof(kKind) - 1, /*clear_bg=*/0,
                                 &GetHostVtable(), this);
  if (surface_id_ <= 0) {
    LOG(ERROR) << "[zan-invar] zan_invar_attach failed for window "
               << window_id_;
    return false;
  }

  if (browser_) {
    RebindActiveTabStripObserver();
    if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
      window_group_subscription_ = mgr->RegisterActiveProfileChangedCallback(
          base::BindRepeating(&ZanInvarSidebar::OnActiveProfileChanged,
                              weak_factory_.GetWeakPtr()));
    }
    if (auto* store = ZanSharedStore::GetInstance()) {
      shared_store_subscription_ = store->RegisterChangeCallback(
          base::BindRepeating(
              [](base::WeakPtr<ZanInvarSidebar> self, uintptr_t /*origin_id*/,
                 const base::DictValue& payload) {
                if (!self) {
                  return;
                }
                const std::string* scope = payload.FindString("scope");
                const std::string* changed_pid =
                    payload.FindString("profileId");
                if (scope && *scope == "profile" && changed_pid &&
                    *changed_pid != self->GetActiveProfileId()) {
                  return;
                }
                self->RefreshSharedStoreState();
              },
              weak_factory_.GetWeakPtr()));
    }
    RefreshSharedStoreState();
  }

  loader->set_insets()(surface_id_, top_inset_, leading_inset_);
  PushSnapshot();
  return true;
}

bool ZanInvarSidebar::OnAddedToWidget() {
  if (surface_id_ <= 0 || !host_view_) {
    return false;
  }
  if (attached_to_host_view_) {
    return true;
  }
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (!loader->is_loaded()) {
    return false;
  }
  void* native_view = loader->native_view()(surface_id_);
  if (!native_view) {
    LOG(ERROR) << "[zan-invar] zan_invar_native_view returned null for surface "
               << surface_id_;
    return false;
  }
  if (!AttachInvarNativeViewPlatform(host_view_, native_view)) {
    LOG(ERROR) << "[zan-invar] platform attach failed for sidebar surface "
               << surface_id_;
    return false;
  }
  attached_to_host_view_ = true;
  loader->set_insets()(surface_id_, top_inset_, leading_inset_);
  PushSnapshot();
  return true;
}

void ZanInvarSidebar::OnRemovedFromWidget() {
  if (attached_to_host_view_ && host_view_) {
    void* native_view =
        (surface_id_ > 0 && ZanInvarLoader::Get()->is_loaded())
            ? ZanInvarLoader::Get()->native_view()(surface_id_)
            : nullptr;
    DetachInvarNativeViewPlatform(host_view_, native_view);
    attached_to_host_view_ = false;
  }
}

void ZanInvarSidebar::OnHostBoundsChanged() {
  if (!attached_to_host_view_ || !host_view_ || surface_id_ <= 0 ||
      !ZanInvarLoader::Get()->is_loaded()) {
    return;
  }
  void* native_view = ZanInvarLoader::Get()->native_view()(surface_id_);
  if (native_view) {
    SyncInvarNativeViewBoundsPlatform(host_view_, native_view);
  }
}

base::DictValue ZanInvarSidebar::BuildOverlaySnapshot(
    const base::DictValue& overlay_request,
    bool open) const {
  base::DictValue snap = BuildSnapshot();
  base::DictValue ov;
  ov.Set("open", open);
  if (const std::string* intent = overlay_request.FindString("intent")) {
    ov.Set("intent", *intent);
  } else {
    ov.Set("intent", "command");
  }
  if (const std::string* scope = overlay_request.FindString("scope")) {
    ov.Set("scope", *scope);
  } else {
    ov.Set("scope", "all");
  }
  if (const std::string* q = overlay_request.FindString("initialQuery")) {
    ov.Set("initialQuery", *q);
  } else {
    ov.Set("initialQuery", "");
  }
  if (auto seq = overlay_request.FindInt("seq")) {
    ov.Set("seq", *seq);
  } else {
    ov.Set("seq", 0);
  }
  snap.Set("overlay", std::move(ov));
  return snap;
}

void ZanInvarSidebar::HandleOverlayInvokeJson(uint64_t req_id,
                                              int32_t reply_surface_id,
                                              const std::string& method,
                                              const std::string& params_json) {
  HandleInvokeJson(req_id, reply_surface_id, method, params_json);
}

void ZanInvarSidebar::SetInsets(int top_inset, int leading_inset) {
  top_inset_ = top_inset;
  leading_inset_ = leading_inset;
  if (surface_id_ > 0 && ZanInvarLoader::Get()->is_loaded()) {
    ZanInvarLoader::Get()->set_insets()(surface_id_, top_inset_,
                                        leading_inset_);
  }
}

void ZanInvarSidebar::PushSnapshot() {
  if (surface_id_ <= 0 || !ZanInvarLoader::Get()->is_loaded()) {
    return;
  }
  std::optional<std::string> encoded = base::WriteJson(BuildSnapshot());
  if (!encoded) {
    return;
  }
  ZanInvarLoader::Get()->push_snapshot()(
      surface_id_, encoded->data(), static_cast<uint32_t>(encoded->size()));
  if (shell_view_) {
    shell_view_->NotifyOverlaySnapshotUpdated();
  }
}

void ZanInvarSidebar::OnTabStripModelChanged(
    TabStripModel* /*tab_strip_model*/,
    const TabStripModelChange& /*change*/,
    const TabStripSelectionChange& /*selection*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnTabChangedAt(tabs::TabInterface* /*tab*/,
                                     TabChangeType /*change_type*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnTabPinnedStateChanged(tabs::TabInterface* /*tab*/,
                                              int /*index*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnSplitTabChanged(const SplitTabChange& /*change*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnTabStripModelDestroyed(TabStripModel* tab_strip_model) {
  if (observed_model_ == tab_strip_model) {
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
}

// static
void ZanInvarSidebar::OnInvokeJsonThunk(void* host_ctx,
                                        uint64_t req_id,
                                        const char* method,
                                        uint32_t method_len,
                                        const char* params_json,
                                        uint32_t params_len) {
  if (!host_ctx || !method) {
    return;
  }
  auto* self = static_cast<ZanInvarSidebar*>(host_ctx);
  std::string m(method, method_len);
  std::string p =
      (params_json && params_len > 0) ? std::string(params_json, params_len)
                                      : std::string("{}");
  self->HandleInvokeJson(req_id, self->surface_id_, m, p);
}

// static
void ZanInvarSidebar::OnSetDragRectsThunk(void* host_ctx,
                                          const ZanInvarRect* rects,
                                          uint32_t count) {
  if (!host_ctx) {
    return;
  }
  static_cast<ZanInvarSidebar*>(host_ctx)->HandleSetDragRects(rects, count);
}

// static
void ZanInvarSidebar::OnUnhandledKeyThunk(void* host_ctx,
                                          uint32_t key_code,
                                          uint32_t mods) {
  if (!host_ctx) {
    return;
  }
  static_cast<ZanInvarSidebar*>(host_ctx)->HandleUnhandledKey(key_code, mods);
}

void ZanInvarSidebar::HandleInvokeJson(uint64_t req_id,
                                       int32_t reply_surface_id,
                                       const std::string& method,
                                       const std::string& params_json) {
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  if (!browser_ || !active_browser) {
    Reply(reply_surface_id, req_id, false, base::Value("no_browser"));
    return;
  }
  TabStripModel* model = active_browser->GetTabStripModel();
  if (!model) {
    Reply(reply_surface_id, req_id, false, base::Value("no_tab_strip"));
    return;
  }

  std::optional<base::DictValue> parsed = base::JSONReader::ReadDict(
      params_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  const base::DictValue empty_params;
  const base::DictValue& params = parsed ? *parsed : empty_params;

  if (method == "getSnapshot") {
    Reply(reply_surface_id, req_id, true, base::Value(BuildSnapshot()));
    return;
  }

  if (method == "setTopToolbarVisible") {
    auto visible = params.FindBool("visible");
    if (!visible) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_visible"));
      return;
    }
    // Always target the top-level host browser (member browsers always hide
    // their own top toolbar by Route D design).
    const bool ok = SetTopToolbarVisible(browser_, *visible);
    PushSnapshot();
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "setSidebarWidth") {
    auto width = params.FindInt("width");
    if (!width || *width < 160 || *width > 520) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_width"));
      return;
    }
    const bool ok = shell_view_ && shell_view_->ResizeSidebarToWidth(*width);
    PushSnapshot();
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "showProfileInWindow") {
    Profile* host_profile = browser_->GetProfile();
    if (!host_profile || host_profile->IsOffTheRecord() ||
        host_profile->IsGuestSession()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("off_the_record_disallowed"));
      return;
    }
    const std::string* id = params.FindString("id");
    if (!id || id->empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_profile_id"));
      return;
    }
    std::string requested_space_id;
    if (const std::string* space_id = params.FindString("spaceId");
        space_id && !space_id->empty()) {
      requested_space_id = *space_id;
    }
    const std::string* raw_url = params.FindString("url");
    GURL initial_url =
        (raw_url && !raw_url->empty())
            ? ResolveNavUrl(host_profile, *raw_url).url
            : GURL();
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    ProfileAttributesEntry* entry = FindProfileEntryById(pm, *id);
    if (!entry) {
      Reply(reply_surface_id, req_id, false, base::Value("profile_not_found"));
      return;
    }
    const uint64_t seq = ++show_profile_seq_;
    pm->LoadProfileByPath(
        entry->GetPath(), /*incognito=*/false,
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, int32_t reply_sid,
               uint64_t rid, uint64_t seq, std::string requested_space_id,
               GURL url, Profile* loaded) {
              if (!self || !self->browser_) {
                return;
              }
              if (seq != self->show_profile_seq_) {
                self->Reply(reply_sid, rid, true, base::Value(false));
                return;
              }
              if (!loaded) {
                self->Reply(reply_sid, rid, false,
                            base::Value("profile_load_failed"));
                return;
              }
              ZanWindowGroup* group =
                  ZanWindowGroupManager::GetInstance()->GetOrCreateGroup(
                      self->browser_);
              const bool ok = group && group->ShowProfile(loaded, url);
              if (ok && !requested_space_id.empty()) {
                self->active_space_id_ = requested_space_id;
              }
              self->RebindActiveTabStripObserver();
              self->ReconcileActiveSpaceId();
              self->RefreshSharedStoreState();
              self->PushSnapshot();
              self->Reply(reply_sid, rid, ok, base::Value(ok));
            },
            weak_factory_.GetWeakPtr(), reply_surface_id, req_id, seq,
            std::move(requested_space_id), std::move(initial_url)));
    return;
  }

  if (method == "activateTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    model->ActivateTabAt(*idx);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "createTab") {
    const std::string* url = params.FindString("url");
    if (url && !url->empty()) {
      chrome::AddTabAt(active_browser,
                       ResolveNavUrl(active_browser->GetProfile(), *url).url,
                       -1, true);
    } else {
      ScopedBypassShortcutIntercept bypass;
      chrome::ExecuteCommand(active_browser, IDC_NEW_TAB);
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "closeTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    model->CloseWebContentsAt(
        *idx, TabCloseTypes::CLOSE_USER_GESTURE |
                  TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "navigate") {
    const std::string* raw_url = params.FindString("url");
    if (!raw_url) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_url"));
      return;
    }
    int idx = model->active_index();
    if (auto id = params.FindInt("id")) {
      if (auto found = FindTabIndexById(model, *id)) {
        idx = *found;
      }
    }
    content::WebContents* wc =
        (idx >= 0 && idx < model->count()) ? model->GetWebContentsAt(idx)
                                           : nullptr;
    if (!wc) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    const ResolvedNav nav =
        ResolveNavUrl(active_browser->GetProfile(), *raw_url);
    wc->GetController().LoadURL(nav.url, content::Referrer(), nav.transition,
                                std::string());
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "executeCommand") {
    const std::string* cmd = params.FindString("command");
    const int cmd_id = cmd ? ResolveCommandId(*cmd) : 0;
    if (cmd_id == 0) {
      Reply(reply_surface_id, req_id, false, base::Value("unknown_command"));
      return;
    }
    ScopedBypassShortcutIntercept bypass;
    chrome::ExecuteCommand(active_browser, cmd_id);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "toggleSidebar") {
    if (state_controller_) {
      state_controller_->RequestCollapse(!state_controller_->IsCollapsed());
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    Reply(reply_surface_id, req_id, false, base::Value("no_state_controller"));
    return;
  }

  if (method == "openCommandOverlay") {
    const std::string* intent = params.FindString("intent");
    const std::string* scope = params.FindString("scope");
    const std::string* query = params.FindString("initialQuery");
    const bool ok =
        shell_view_ &&
        shell_view_->ShowCommandOverlay(
            intent ? *intent : "command", scope ? *scope : "all",
            query ? *query : std::string());
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "setTabPinned") {
    auto id = params.FindInt("id");
    auto pinned = params.FindBool("pinned");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx || !pinned) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_pin"));
      return;
    }
    model->SetTabPinned(*idx, *pinned);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setTabMuted") {
    auto id = params.FindInt("id");
    auto muted = params.FindBool("muted");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx || !muted) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_mute"));
      return;
    }
    const bool ok = SetTabMuted(model->GetWebContentsAt(*idx), *muted);
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  Reply(reply_surface_id, req_id, false, base::Value("unknown_method"));
}

void ZanInvarSidebar::HandleSetDragRects(const ZanInvarRect* rects,
                                         uint32_t count) {
  SkRegion region;
  if (rects && count > 0) {
    const size_t clamped = count > 64u ? 64u : static_cast<size_t>(count);
    // SAFETY: Caller (`zan_invar_bridge.c` on the UI thread) guarantees `rects`
    // points to at least `count` valid `ZanInvarRect` entries for this call.
    const auto rect_span =
        UNSAFE_BUFFERS(base::span<const ZanInvarRect>(rects, clamped));
    for (const ZanInvarRect& r : rect_span) {
      const int x = static_cast<int>(std::lround(r.x));
      const int y = static_cast<int>(std::lround(r.y));
      const int w = static_cast<int>(std::lround(r.w));
      const int h = static_cast<int>(std::lround(r.h));
      if (w > 0 && h > 0) {
        region.op(SkIRect::MakeXYWH(x, y, w, h), SkRegion::kUnion_Op);
      }
    }
  }
  if (shell_view_) {
    shell_view_->SetDraggableRegion(std::move(region));
  }
}

void ZanInvarSidebar::HandleUnhandledKey(uint32_t /*key_code*/,
                                         uint32_t /*mods*/) {
  // Host-level Cmd+K/T/W/L shortcuts pass through AppKit's performKeyEquivalent
  // in embedded mode; keep hook ready for Stage 2 custom keybindings.
}

void ZanInvarSidebar::Reply(int32_t target_surface_id,
                            uint64_t req_id,
                            bool ok,
                            const base::Value& value) {
  if (req_id == 0 || target_surface_id <= 0 ||
      !ZanInvarLoader::Get()->is_loaded()) {
    return;
  }
  std::optional<std::string> encoded = base::WriteJson(value);
  const std::string payload = encoded ? *encoded : std::string("null");
  ZanInvarLoader::Get()->invoke_reply()(
      target_surface_id, req_id, ok ? 1 : 0, payload.data(),
      static_cast<uint32_t>(payload.size()));
}

base::DictValue ZanInvarSidebar::BuildSnapshot() const {
  base::DictValue snap;
  const std::string active_profile_id = GetActiveProfileId();
  snap.Set("windowId", window_id_);
  snap.Set("activeProfileId", active_profile_id);
  snap.Set("activeSpaceId", active_space_id_);
  snap.Set("topInset", top_inset_);
  snap.Set("leadingInset", leading_inset_);
  BrowserView* host_bv =
      browser_ ? BrowserView::GetBrowserViewForBrowser(browser_) : nullptr;
  snap.Set("topToolbarVisible",
           host_bv ? host_bv->IsToolbarVisible()
                   : !IsTopToolbarHiddenForBrowser(browser_));
  snap.Set("sidebarWidth",
           state_controller_ ? state_controller_->GetUncollapsedWidth() : 240);

  base::ListValue spaces_out;
  for (const base::Value& item : cached_spaces_) {
    if (const base::DictValue* sp = item.GetIfDict()) {
      base::DictValue out;
      if (const std::string* id = sp->FindString("id")) {
        out.Set("id", *id);
      }
      if (const std::string* name = sp->FindString("name")) {
        out.Set("name", *name);
      }
      out.Set("profileId", EffectiveSpaceProfileId(*sp));
      spaces_out.Append(std::move(out));
    }
  }
  snap.Set("spaces", std::move(spaces_out));

  base::ListValue favorites_out;
  if (cached_favorites_profile_id_ == active_profile_id) {
    for (const base::Value& item : cached_favorites_) {
      if (const base::DictValue* fav = item.GetIfDict()) {
        const std::string* url = fav->FindString("url");
        if (!url || url->empty()) {
          continue;
        }
        base::DictValue out;
        if (const std::string* id = fav->FindString("id")) {
          out.Set("id", *id);
        }
        if (const std::string* title = fav->FindString("title")) {
          out.Set("title", *title);
        }
        out.Set("url", *url);
        favorites_out.Append(std::move(out));
      }
    }
  }
  snap.Set("favorites", std::move(favorites_out));

  base::ListValue tabs;
  int active_tab_id = -1;
  bool can_go_back = false;
  bool can_go_forward = false;
  std::string active_url;

  if (BrowserWindowInterface* active_browser = GetActiveBrowser()) {
    if (TabStripModel* model = active_browser->GetTabStripModel()) {
      const int active_index = model->active_index();
      for (int i = 0; i < model->count(); ++i) {
        content::WebContents* wc = model->GetWebContentsAt(i);
        if (!wc) {
          continue;
        }
        const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
        base::DictValue entry;
        entry.Set("id", tab_id);
        entry.Set("title", base::UTF16ToUTF8(wc->GetTitle()));
        const std::string url = wc->GetVisibleURL().spec();
        entry.Set("url", url);
        entry.Set("pinned", model->IsTabPinned(i));
        entry.Set("loading", wc->IsLoading());
        PopulateTabMeta(wc, entry);
        if (i == active_index) {
          active_tab_id = tab_id;
          active_url = url;
          can_go_back = wc->GetController().CanGoBack();
          can_go_forward = wc->GetController().CanGoForward();
        }
        tabs.Append(std::move(entry));
      }
    }
  }

  snap.Set("activeTabId", active_tab_id);
  snap.Set("activeUrl", active_url);
  snap.Set("canGoBack", can_go_back);
  snap.Set("canGoForward", can_go_forward);
  snap.Set("tabs", std::move(tabs));
  return snap;
}

std::optional<int> ZanInvarSidebar::FindTabIndexById(TabStripModel* model,
                                                     int tab_id) const {
  if (!model) {
    return std::nullopt;
  }
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (wc && sessions::SessionTabHelper::IdForTab(wc).id() == tab_id) {
      return i;
    }
  }
  return std::nullopt;
}

void ZanInvarSidebar::DetachSurface() {
  if (attached_to_host_view_ && host_view_) {
    void* native_view =
        (surface_id_ > 0 && ZanInvarLoader::Get()->is_loaded())
            ? ZanInvarLoader::Get()->native_view()(surface_id_)
            : nullptr;
    DetachInvarNativeViewPlatform(host_view_, native_view);
    attached_to_host_view_ = false;
  }
  if (surface_id_ > 0) {
    if (ZanInvarLoader::Get()->is_loaded()) {
      ZanInvarLoader::Get()->detach()(surface_id_);
    }
    surface_id_ = -1;
  }
}

}  // namespace zan
