#include "chrome/browser/ui/zan/zan_window_group.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "base/auto_reset.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/nuke_profile_directory_utils.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_window.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/unload_controller.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/contents_web_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "components/sessions/content/session_tab_helper.h"
#include "ui/base/base_window.h"
#include "ui/base/mojom/window_open_disposition.mojom.h"
#include "ui/base/page_transition_types.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "url/origin.h"

namespace zan {

namespace {

views::Widget* WidgetForBrowser(BrowserWindowInterface* browser) {
  if (!browser) {
    return nullptr;
  }
  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser);
  return bv ? bv->GetWidget() : nullptr;
}

std::string ProfileIdFor(const Profile* profile) {
  if (!profile) {
    return std::string();
  }
  const Profile* orig = profile->GetOriginalProfile();
  return (orig ? orig : profile)->GetPath().BaseName().AsUTF8Unsafe();
}

base::DictValue RectToDict(const gfx::Rect& r) {
  base::DictValue d;
  d.Set("x", r.x());
  d.Set("y", r.y());
  d.Set("width", r.width());
  d.Set("height", r.height());
  return d;
}

bool HasChromiumProfileDeletionKeepAlive(ProfileManager* pm,
                                         const base::FilePath& profile_path) {
  if (!pm || profile_path.empty()) {
    return false;
  }
  const auto keep_alives = pm->GetKeepAlivesByPath(profile_path);
  auto it = keep_alives.find(ProfileKeepAliveOrigin::kProfileDeletionProcess);
  return it != keep_alives.end() && it->second > 0;
}

bool IsRegularNonMemberHost(BrowserWindowInterface* browser) {
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
      IsMemberBrowser(browser)) {
    return false;
  }
  Profile* prof = browser->GetProfile();
  return prof && !prof->IsOffTheRecord() && !prof->IsGuestSession();
}

}  // namespace

bool& OrphanReconcileNeeded() {
  static bool needed = true;
  return needed;
}

bool IsProfileDeletionCommitted(const std::string& profile_id,
                                const base::FilePath& profile_path) {
  if (profile_id.empty()) {
    return false;
  }
  if (GlobalProfileMigrationGate().state(profile_id) ==
      ProfileMigrationState::kDeleting) {
    return true;
  }
  return !profile_path.empty() &&
         IsProfileDirectoryMarkedForDeletion(profile_path);
}

bool IsProfileIdDeletionInFlight(ProfileManager* pm,
                                 const std::string& profile_id,
                                 const base::FilePath& profile_path) {
  if (IsProfileDeletionCommitted(profile_id, profile_path)) {
    return true;
  }
  return HasChromiumProfileDeletionKeepAlive(pm, profile_path);
}

bool IsProfileDeletionInFlight(const Profile* profile) {
  if (!profile) {
    return false;
  }
  const Profile* orig = profile->GetOriginalProfile();
  const Profile* target = orig ? orig : profile;
  ProfileManager* pm =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  return IsProfileIdDeletionInFlight(pm, ProfileIdFor(target),
                                     target->GetPath());
}

bool HasRegularHostForProfile(const std::string& profile_id) {
  if (profile_id.empty()) {
    return false;
  }
  bool found = false;
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    collection->ForEach(
        [&](BrowserWindowInterface* b) {
          if (IsRegularNonMemberHost(b) &&
              ProfileIdFor(b->GetProfile()) == profile_id) {
            found = true;
            return false;
          }
          return true;
        },
        BrowserCollection::Order::kActivation);
  }
  return found;
}

bool HasSurvivingRegularHost(const std::string& excluding_profile_id) {
  bool found = false;
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    collection->ForEach(
        [&](BrowserWindowInterface* b) {
          if (!IsRegularNonMemberHost(b)) {
            return true;
          }
          const std::string pid = ProfileIdFor(b->GetProfile());
          if (pid == excluding_profile_id ||
              IsProfileDeletionInFlight(b->GetProfile())) {
            return true;
          }
          if (const UnloadController* uc = UnloadController::From(b);
              uc && uc->is_attempting_to_close_browser()) {
            return true;
          }
          found = true;
          return false;
        },
        BrowserCollection::Order::kActivation);
  }
  return found;
}

void EnsureSurvivingHostWindowForProfile(const std::string& deleted_pid,
                                         Profile* survivor) {
  if (!survivor || survivor->IsOffTheRecord() || survivor->IsGuestSession()) {
    return;
  }
  if (g_browser_process && g_browser_process->IsShuttingDown()) {
    return;
  }
  if (HasSurvivingRegularHost(deleted_pid) ||
      IsProfileDeletionInFlight(survivor)) {
    return;
  }
  profiles::OpenBrowserWindowForProfile(
      base::DoNothing(), /*always_create=*/false, /*is_new_profile=*/false,
      /*open_command_line_urls=*/false, survivor);
}

void EnsureSurvivingHostAfterRemoval(ProfileManager* pm,
                                     const std::string& deleted_pid,
                                     const base::FilePath& deleted_path,
                                     const base::FilePath& fallback_path) {
  if (!pm || (g_browser_process && g_browser_process->IsShuttingDown()) ||
      HasSurvivingRegularHost(deleted_pid)) {
    return;
  }
  const base::FilePath guest_path = ProfileManager::GetGuestProfilePath();
  auto is_valid_survivor_path = [&](const base::FilePath& candidate) -> bool {
    if (candidate.empty() || candidate == deleted_path ||
        candidate == guest_path) {
      return false;
    }
    ProfileAttributesEntry* entry =
        pm->GetProfileAttributesStorage().GetProfileAttributesWithPath(
            candidate);
    if (!entry || entry->IsOmitted()) {
      return false;
    }
    return !IsProfileIdDeletionInFlight(
        pm, candidate.BaseName().AsUTF8Unsafe(), candidate);
  };

  base::FilePath target_path;
  const base::FilePath last_used = pm->GetLastUsedProfileDir();
  if (is_valid_survivor_path(last_used)) {
    target_path = last_used;
  } else if (is_valid_survivor_path(fallback_path)) {
    target_path = fallback_path;
  }
  if (target_path.empty()) {
    return;
  }
  if (Profile* loaded = pm->GetProfileByPath(target_path)) {
    EnsureSurvivingHostWindowForProfile(deleted_pid, loaded);
    return;
  }
  pm->LoadProfileByPath(
      target_path, /*incognito=*/false,
      base::BindOnce(&EnsureSurvivingHostWindowForProfile, deleted_pid));
}

ZanWindowGroup::ZanWindowGroup(BrowserWindowInterface* host)
    : host_(host), active_profile_(host ? host->GetProfile() : nullptr) {
  if (BrowserView* bv =
          host_ ? BrowserView::GetBrowserViewForBrowser(host_) : nullptr) {
    if (views::Widget* hw = bv->GetWidget()) {
      host_widget_observation_.Observe(hw);
    }
    if (views::View* container = bv->contents_container()) {
      host_contents_container_ = container;
      view_observations_.AddObservation(container);
    }
  }
}

ZanWindowGroup::~ZanWindowGroup() {
  view_observations_.RemoveAllObservations();
  hidden_host_web_views_.clear();
  host_contents_container_ = nullptr;
  member_widget_observations_.RemoveAllObservations();
  host_widget_observation_.Reset();
  DestroyAllMembers();
}

views::Widget* ZanWindowGroup::GetHostWidget() const {
  return WidgetForBrowser(host_);
}

gfx::Rect ZanWindowGroup::GetHostContentBoundsInScreen() const {
  if (!host_) {
    return gfx::Rect();
  }
  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(host_);
  if (!bv) {
    return gfx::Rect();
  }
  if (views::View* container = bv->contents_container()) {
    gfx::Rect rect = container->GetBoundsInScreen();
    if (!rect.IsEmpty()) {
      return rect;
    }
  }
  if (views::Widget* hw = bv->GetWidget()) {
    return hw->GetClientAreaBoundsInScreen();
  }
  return gfx::Rect();
}

BrowserWindowInterface* ZanWindowGroup::active_member() const {
  if (!host_ || !active_profile_ || active_profile_ == host_->GetProfile()) {
    return nullptr;
  }
  auto it = members_.find(active_profile_);
  return it != members_.end() ? it->second.get() : nullptr;
}

views::Widget* ZanWindowGroup::GetActiveMemberWidget() const {
  return WidgetForBrowser(active_member());
}

void ZanWindowGroup::SetHostContentVisible(bool visible) {
  if (!host_) {
    return;
  }
  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(host_);
  if (!bv) {
    return;
  }
  // Hide/show ALL visible ContentsWebViews (including both Split View panes),
  // leaving contents_container() visible and laid out for bounds tracking.
  if (!visible) {
    for (ContentsWebView* wv : bv->GetAllVisibleContentsWebViews()) {
      if (!wv) {
        continue;
      }
      if (!std::ranges::contains(hidden_host_web_views_, wv)) {
        hidden_host_web_views_.push_back(wv);
        if (!view_observations_.IsObservingSource(wv)) {
          view_observations_.AddObservation(wv);
        }
      }
      wv->SetVisible(false);
    }
    if (views::WebView* active_wv = bv->GetActiveContentsWebView();
        active_wv && active_wv->GetVisible()) {
      if (!std::ranges::contains(hidden_host_web_views_, active_wv)) {
        hidden_host_web_views_.push_back(active_wv);
        if (!view_observations_.IsObservingSource(active_wv)) {
          view_observations_.AddObservation(active_wv);
        }
      }
      active_wv->SetVisible(false);
    }
    return;
  }

  for (views::View* v : hidden_host_web_views_) {
    if (v) {
      if (v != host_contents_container_ &&
          view_observations_.IsObservingSource(v)) {
        view_observations_.RemoveObservation(v);
      }
      v->SetVisible(true);
    }
  }
  hidden_host_web_views_.clear();
  if (views::WebView* active_wv = bv->GetActiveContentsWebView()) {
    active_wv->SetVisible(true);
  }
}

void ZanWindowGroup::HideMember(BrowserWindowInterface* member) {
  if (!member) {
    return;
  }
  // Widget::Hide() natively drives member WebContents visibility to HIDDEN.
  if (views::Widget* mw = WidgetForBrowser(member)) {
    if (mw->IsVisible()) {
      mw->Hide();
    }
  }
}

namespace {

bool IsLiveAvailableHost(BrowserWindowInterface* browser) {
  if (!IsRegularNonMemberHost(browser)) {
    return false;
  }
  if (IsProfileDeletionInFlight(browser->GetProfile())) {
    return false;
  }
  if (const UnloadController* uc = UnloadController::From(browser);
      uc && uc->is_attempting_to_close_browser()) {
    return false;
  }
  return true;
}

int OpenExternalUrlInBrowser(BrowserWindowInterface* browser,
                             const GURL& target_url,
                             bool is_untrusted_launch,
                             bool open_in_background = false) {
  if (!browser || !target_url.is_valid()) {
    return 0;
  }
  const bool has_existing_tabs =
      browser->GetTabStripModel() && !browser->GetTabStripModel()->empty();
  const bool bg = open_in_background && has_existing_tabs;
  NavigateParams params(browser, target_url, ui::PAGE_TRANSITION_AUTO_TOPLEVEL);
  params.disposition = bg ? ui::mojom::WindowOpenDisposition::kNewBackgroundTab
                          : ui::mojom::WindowOpenDisposition::kNewForegroundTab;
  params.tabstrip_add_types = bg ? AddTabTypes::ADD_NONE : AddTabTypes::ADD_ACTIVE;
  if (is_untrusted_launch) {
    params.initiator_origin = ::url::Origin();
  }
  Navigate(&params);
  if (params.navigated_or_inserted_contents) {
    return sessions::SessionTabHelper::IdForTab(
               params.navigated_or_inserted_contents)
        .id();
  }
  return 0;
}

}  // namespace

BrowserWindowInterface* ZanWindowGroup::EnsureMember(
    Profile* member_profile,
    const GURL& initial_url,
    bool is_untrusted_launch) {
  if (!host_ || !host_->GetProfile() || !member_profile ||
      host_->GetProfile()->IsOffTheRecord() ||
      host_->GetProfile()->IsGuestSession() ||
      member_profile->IsOffTheRecord() || member_profile->IsGuestSession() ||
      member_profile->GetOriginalProfile() ==
          host_->GetProfile()->GetOriginalProfile()) {
    return nullptr;
  }
  if (const UnloadController* host_uc = UnloadController::From(host_);
      (host_uc && host_uc->is_attempting_to_close_browser()) ||
      IsProfileDeletionInFlight(host_->GetProfile()) ||
      IsProfileDeletionInFlight(member_profile)) {
    return nullptr;
  }
  if (auto it = members_.find(member_profile); it != members_.end()) {
    return it->second.get();
  }
  if (GetBrowserWindowCreationStatusForProfile(*member_profile) !=
      BrowserWindowInterface::CreationStatus::kOk) {
    return nullptr;
  }

  views::Widget* host_widget = GetHostWidget();
  if (!host_widget) {
    return nullptr;
  }

  // Mark profile pending BEFORE CreateBrowserWindow so VerticalTabStripRegionView
  // skips creating a redundant ZanShellView WebContents on frame 0. Do NOT set
  // `vertical_tab_strip_collapsed = true`, which would persist collapsed state
  // into the member Profile's PrefService; ZanMemberBrowserViewLayoutDelegate
  // clears caption exclusions so expanded VTS already computes width 0.
  BrowserWindowInterface* member = nullptr;
  {
    ScopedPendingMemberProfile pending(member_profile);
    // Keep Chromium's native BrowserWindowCreateParams capabilities
    // (can_resize/can_maximize/can_fullscreen) so BrowserView binds its live
    // kFullscreenAllowed policy observer to the real base capability; member
    // embedding (NSWindowStyleMaskBorderless / WS_CHILD) already prevents
    // independent resize/maximize/fullscreen while attached, and promotion to
    // standalone automatically honors both initial and runtime policy changes.
    BrowserWindowCreateParams params(member_profile,
                                     /*from_user_gesture=*/true);
    const gfx::Rect initial_bounds = GetHostContentBoundsInScreen();
    if (!initial_bounds.IsEmpty()) {
      params.initial_bounds = initial_bounds;
    }
    member = CreateBrowserWindow(std::move(params));
    if (member) {
      RegisterMemberBrowser(member, host_);
    }
  }
  if (!member || !member->GetTabStripModel()) {
    return nullptr;
  }

  views::Widget* mw = WidgetForBrowser(member);
  if (!mw || !AttachAndConfigureMemberWindowPlatform(mw, host_widget)) {
    if (mw) {
      mw->Close();
    }
    return nullptr;
  }
  mw->SetVisibilityChangedAnimationsEnabled(false);
  if (!member_widget_observations_.IsObservingSource(mw)) {
    member_widget_observations_.AddObservation(mw);
  }

  if (member->GetTabStripModel()->empty()) {
    const GURL target =
        initial_url.is_valid() ? initial_url : GURL("about:blank");
    if (is_untrusted_launch && initial_url.is_valid()) {
      OpenExternalUrlInBrowser(member, target, /*is_untrusted_launch=*/true);
    } else {
      chrome::AddTabAt(member, target, -1, /*foreground=*/true);
    }
  }

  const gfx::Rect bounds = GetHostContentBoundsInScreen();
  if (!bounds.IsEmpty()) {
    base::AutoReset<bool> syncing(&syncing_member_bounds_, true);
    SyncMemberWindowBoundsPlatform(mw, host_widget, bounds);
  }

  members_.emplace(member_profile, member);
  return member;
}

bool ZanWindowGroup::ShowProfile(Profile* target_profile,
                                 const GURL& initial_url,
                                 bool is_untrusted_launch) {
  if (!host_ || !target_profile) {
    return false;
  }
  views::Widget* host_widget = GetHostWidget();
  if (!host_widget) {
    return false;
  }

  // Switching back to the host's own Profile.
  if (target_profile == host_->GetProfile()) {
    if (BrowserWindowInterface* prev = active_member()) {
      HideMember(prev);
    }
    active_profile_ = target_profile;
    SetHostContentVisible(true);
    host_widget->Activate();
    ZanWindowGroupManager::GetInstance()->NotifyActiveProfileChanged(
        host_, active_profile_);
    return true;
  }

  // Block switching an OTR/Guest host onto a member Profile, or attaching a
  // member onto a closing host window or deleting Profile.
  if (!host_->GetProfile() || host_->GetProfile()->IsOffTheRecord() ||
      host_->GetProfile()->IsGuestSession() ||
      target_profile->IsOffTheRecord() || target_profile->IsGuestSession() ||
      (UnloadController::From(host_) &&
       UnloadController::From(host_)->is_attempting_to_close_browser()) ||
      IsProfileDeletionInFlight(host_->GetProfile()) ||
      IsProfileDeletionInFlight(target_profile)) {
    return false;
  }

  BrowserWindowInterface* member =
      EnsureMember(target_profile, initial_url, is_untrusted_launch);
  if (!member) {
    return false;
  }

  if (BrowserWindowInterface* prev = active_member(); prev && prev != member) {
    HideMember(prev);
  } else if (active_profile_ == host_->GetProfile()) {
    SetHostContentVisible(false);
  }

  active_profile_ = target_profile;
  if (views::Widget* mw = WidgetForBrowser(member)) {
    const gfx::Rect bounds = GetHostContentBoundsInScreen();
    if (!bounds.IsEmpty()) {
      base::AutoReset<bool> syncing(&syncing_member_bounds_, true);
      SyncMemberWindowBoundsPlatform(mw, host_widget, bounds);
    }
    if (!mw->IsVisible()) {
      mw->Show();
    } else {
      mw->Activate();
    }
  }
  ZanWindowGroupManager::GetInstance()->NotifyActiveProfileChanged(
      host_, active_profile_);
  return true;
}

bool ZanWindowGroup::OpenUrlInProfile(Profile* target_profile,
                                      const GURL& url,
                                      bool is_untrusted_launch,
                                      bool open_in_background,
                                      int* out_tab_id) {
  if (out_tab_id) {
    *out_tab_id = 0;
  }
  if (!host_ || !target_profile || !url.is_valid()) {
    return false;
  }
  if (!IsLiveAvailableHost(host_) ||
      IsProfileDeletionInFlight(target_profile)) {
    return false;
  }
  views::Widget* host_widget = GetHostWidget();
  if (!host_widget) {
    return false;
  }

  if (open_in_background) {
    if (target_profile == host_->GetProfile()) {
      const int tid = OpenExternalUrlInBrowser(host_, url, is_untrusted_launch,
                                               /*open_in_background=*/true);
      if (out_tab_id) {
        *out_tab_id = tid;
      }
      if (!host_widget->IsVisible()) {
        host_widget->ShowInactive();
      }
      return true;
    }
    const bool had_member = members_.contains(target_profile);
    BrowserWindowInterface* member =
        had_member ? members_.at(target_profile).get()
                   : EnsureMember(target_profile, url, is_untrusted_launch);
    if (!member) {
      return false;
    }
    int tid = 0;
    if (had_member) {
      tid = OpenExternalUrlInBrowser(member, url, is_untrusted_launch,
                                     /*open_in_background=*/true);
    } else if (TabStripModel* m = member->GetTabStripModel()) {
      if (content::WebContents* wc = m->GetActiveWebContents()) {
        tid = sessions::SessionTabHelper::IdForTab(wc).id();
      }
    }
    if (out_tab_id) {
      *out_tab_id = tid;
    }
    if (!host_widget->IsVisible()) {
      host_widget->ShowInactive();
    }
    return true;
  }

  if (target_profile == host_->GetProfile()) {
    if (!ShowProfile(target_profile, GURL())) {
      return false;
    }
    const int tid = OpenExternalUrlInBrowser(host_, url, is_untrusted_launch,
                                             /*open_in_background=*/false);
    if (out_tab_id) {
      *out_tab_id = tid;
    }
    host_widget->Show();
    host_widget->Activate();
    return true;
  }

  const bool had_member = members_.contains(target_profile);
  if (!had_member) {
    if (!ShowProfile(target_profile, url, is_untrusted_launch)) {
      return false;
    }
    if (BrowserWindowInterface* member = active_member()) {
      if (TabStripModel* m = member->GetTabStripModel()) {
        if (content::WebContents* wc = m->GetActiveWebContents()) {
          if (out_tab_id) {
            *out_tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
          }
        }
      }
    }
    host_widget->Show();
    if (views::Widget* mw = GetActiveMemberWidget()) {
      mw->Show();
      mw->Activate();
    }
    return true;
  }

  if (!ShowProfile(target_profile, GURL())) {
    return false;
  }
  BrowserWindowInterface* member = active_member();
  if (!member) {
    return false;
  }
  const int tid = OpenExternalUrlInBrowser(member, url, is_untrusted_launch,
                                           /*open_in_background=*/false);
  if (out_tab_id) {
    *out_tab_id = tid;
  }
  host_widget->Show();
  if (views::Widget* mw = WidgetForBrowser(member)) {
    mw->Show();
    mw->Activate();
  }
  return true;
}

bool ZanWindowGroup::CloseProfileMember(Profile* target_profile) {
  if (!host_ || !target_profile || target_profile == host_->GetProfile()) {
    return false;
  }
  auto it = members_.find(target_profile);
  if (it == members_.end()) {
    return false;
  }
  BrowserWindowInterface* member = it->second.get();
  if (active_profile_ == target_profile) {
    HideMember(member);
    active_profile_ = host_->GetProfile();
    SetHostContentVisible(true);
    ZanWindowGroupManager::GetInstance()->NotifyActiveProfileChanged(
        host_, active_profile_);
  }
  // Keep `member` tracked in `members_` until `OnBrowserClosed` fires so a
  // `beforeunload` cancellation cannot leave an untracked duplicate Browser.
  if (views::Widget* mw = WidgetForBrowser(member)) {
    mw->Close();
  }
  return true;
}

void ZanWindowGroup::SyncActiveMemberBounds() {
  if (!host_ || !active_profile_ || active_profile_ == host_->GetProfile()) {
    return;
  }
  auto it = members_.find(active_profile_);
  if (it == members_.end() || !it->second) {
    return;
  }
  views::Widget* mw = WidgetForBrowser(it->second.get());
  views::Widget* hw = GetHostWidget();
  const gfx::Rect bounds = GetHostContentBoundsInScreen();
  if (mw && hw && !bounds.IsEmpty()) {
    base::AutoReset<bool> syncing(&syncing_member_bounds_, true);
    SyncMemberWindowBoundsPlatform(mw, hw, bounds);
  }
}

void ZanWindowGroup::RescueSurvivingMembers() {
  host_was_deleting_ = true;
  if (!host_ || (g_browser_process && g_browser_process->IsShuttingDown())) {
    return;
  }
  std::vector<std::pair<Profile*, BrowserWindowInterface*>> to_rescue;
  for (auto& [profile, member] : members_) {
    if (!profile || !member || !member->GetTabStripModel() ||
        member->GetTabStripModel()->empty()) {
      continue;
    }
    if (profile->IsOffTheRecord() || profile->IsGuestSession() ||
        GlobalProfileMigrationGate().state(ProfileIdFor(profile)) ==
            ProfileMigrationState::kDeleting) {
      continue;
    }
    to_rescue.emplace_back(profile, member.get());
  }
  for (auto& [member_profile, member] : to_rescue) {
    TabStripModel* src_model = member->GetTabStripModel();
    if (!src_model || src_model->empty()) {
      continue;
    }
    BrowserWindowInterface* target = nullptr;
    if (auto* collection = GlobalBrowserCollection::GetInstance()) {
      collection->ForEach(
          [&](BrowserWindowInterface* b) {
            if (!b || b == host_ || b == member ||
                b->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
                IsMemberBrowser(b) || b->GetProfile() != member_profile ||
                !b->GetTabStripModel()) {
              return true;
            }
            if (const UnloadController* uc = UnloadController::From(b);
                uc && uc->is_attempting_to_close_browser()) {
              return true;
            }
            target = b;
            return false;
          },
          BrowserCollection::Order::kActivation);
    }
    if (!target &&
        GetBrowserWindowCreationStatusForProfile(*member_profile) ==
            BrowserWindowInterface::CreationStatus::kOk) {
      BrowserWindowCreateParams params(member_profile,
                                       /*from_user_gesture=*/true);
      target = CreateBrowserWindow(std::move(params));
    }
    const std::string member_pid = ProfileIdFor(member_profile);
    ZanInvarSidebar::StashTabPlacementsForRescue(host_, member_pid, member);
    if (target && target->GetTabStripModel()) {
      std::vector<int> indices;
      indices.reserve(static_cast<size_t>(src_model->count()));
      for (int i = 0; i < src_model->count(); ++i) {
        indices.push_back(i);
      }
      chrome::MoveTabsToExistingWindow(member, target, indices);
      // If the reused destination Host was currently displaying a different
      // member Profile (hiding its own web contents & sidebar binding), switch
      // it back to `member_profile` so the rescued tabs become immediately
      // visible and their stashed placements are drained into its sidebar.
      if (ZanWindowGroup* target_group =
              ZanWindowGroupManager::GetInstance()->GetGroupForHost(target);
          target_group && target_group->active_profile() != member_profile) {
        target_group->ShowProfile(member_profile, GURL());
      } else if (target->GetWindow()) {
        target->GetWindow()->Show();
        target->GetWindow()->Activate();
      }
      if (src_model->empty()) {
        members_.erase(member_profile);
        if (active_profile_ == member_profile && host_) {
          active_profile_ = host_->GetProfile();
        }
        if (views::Widget* mw = WidgetForBrowser(member)) {
          mw->Close();
        }
      }
      continue;
    }
    // Fallback when creating a new top-level Browser is disallowed (e.g. policy
    // returns non-kOk): detach the live member Widget out of the dying Host,
    // promote it to a full standalone ZanShellView (which drains the stashed
    // per-tab Space/Folder placements), and never close its live tabs.
    UnregisterMemberBrowser(member);
    if (views::Widget* mw = WidgetForBrowser(member)) {
      if (member_widget_observations_.IsObservingSource(mw)) {
        member_widget_observations_.RemoveObservation(mw);
      }
      DetachMemberWindowPlatform(mw, GetHostWidget());
      mw->OnSizeConstraintsChanged();
    }
    PromoteMemberShellForBrowser(member);
    members_.erase(member_profile);
    if (active_profile_ == member_profile && host_) {
      active_profile_ = host_->GetProfile();
    }
  }
}

void ZanWindowGroup::DestroyAllMembers() {
  const bool host_deleting =
      host_was_deleting_ ||
      (host_ && host_->GetProfile() &&
       GlobalProfileMigrationGate().state(ProfileIdFor(host_->GetProfile())) ==
           ProfileMigrationState::kDeleting);
  if (host_deleting) {
    host_was_deleting_ = true;
    RescueSurvivingMembers();
  }
  std::vector<BrowserWindowInterface*> to_close;
  to_close.reserve(members_.size());
  for (auto it = members_.begin(); it != members_.end();) {
    Profile* m_prof = it->first;
    BrowserWindowInterface* member = it->second.get();
    // Safety net: never close a non-empty surviving member during host deletion
    // even across repeated OnBrowserClosed / ~ZanWindowGroup teardown passes.
    const bool surviving_non_empty =
        host_deleting && m_prof &&
        GlobalProfileMigrationGate().state(ProfileIdFor(m_prof)) !=
            ProfileMigrationState::kDeleting &&
        member && member->GetTabStripModel() &&
        !member->GetTabStripModel()->empty();
    if (surviving_non_empty) {
      ++it;
      continue;
    }
    if (member) {
      to_close.push_back(member);
    }
    it = members_.erase(it);
  }
  for (BrowserWindowInterface* member : to_close) {
    if (views::Widget* mw = WidgetForBrowser(member)) {
      mw->Close();
    }
  }
}

void ZanWindowGroup::OnBrowserClosed(BrowserWindowInterface* browser) {
  if (!browser) {
    return;
  }
  if (browser == host_) {
    view_observations_.RemoveAllObservations();
    hidden_host_web_views_.clear();
    host_contents_container_ = nullptr;
    member_widget_observations_.RemoveAllObservations();
    host_widget_observation_.Reset();
    DestroyAllMembers();
    host_ = nullptr;
    active_profile_ = nullptr;
    return;
  }
  for (auto it = members_.begin(); it != members_.end(); ++it) {
    if (it->second == browser) {
      if (views::Widget* mw = WidgetForBrowser(browser);
          mw && member_widget_observations_.IsObservingSource(mw)) {
        member_widget_observations_.RemoveObservation(mw);
      }
      Profile* closing_profile = it->first;
      members_.erase(it);
      if (active_profile_ == closing_profile && host_) {
        active_profile_ = host_->GetProfile();
        SetHostContentVisible(true);
        ZanWindowGroupManager::GetInstance()->NotifyActiveProfileChanged(
            host_, active_profile_);
      }
      break;
    }
  }
}

void ZanWindowGroup::OnWidgetBoundsChanged(views::Widget* widget,
                                           const gfx::Rect& new_bounds) {
  views::Widget* host_widget = GetHostWidget();
  if (widget == host_widget) {
    SyncActiveMemberBounds();
    return;
  }
  // If an external AX / window-tiling tool (Rectangle, Magnet, macOS tiling)
  // repositions or resizes an attached Member window independently, immediately
  // snap it back to the Host's content container so it can never cover the
  // sidebar or detach from the single-window frame.
  if (!syncing_member_bounds_ && widget && widget == GetActiveMemberWidget()) {
    const gfx::Rect expected = GetHostContentBoundsInScreen();
    if (!expected.IsEmpty() && new_bounds != expected) {
      SyncActiveMemberBounds();
    }
  }
}

void ZanWindowGroup::OnWidgetVisibilityChanged(views::Widget* widget,
                                               bool visible) {
  if (widget != GetHostWidget()) {
    return;
  }
  BrowserWindowInterface* member = active_member();
  if (!member) {
    return;
  }
  if (!visible) {
    HideMember(member);
  } else {
    SyncActiveMemberBounds();
    if (views::Widget* mw = WidgetForBrowser(member)) {
      mw->Show();
    }
  }
}

void ZanWindowGroup::OnWidgetDestroying(views::Widget* widget) {
  if (widget != GetHostWidget()) {
    if (widget && member_widget_observations_.IsObservingSource(widget)) {
      member_widget_observations_.RemoveObservation(widget);
    }
    return;
  }
  view_observations_.RemoveAllObservations();
  hidden_host_web_views_.clear();
  host_contents_container_ = nullptr;
  member_widget_observations_.RemoveAllObservations();
  host_widget_observation_.Reset();
  DestroyAllMembers();
}

void ZanWindowGroup::OnViewBoundsChanged(views::View* observed_view) {
  if (observed_view == host_contents_container_) {
    SyncActiveMemberBounds();
  }
}

void ZanWindowGroup::OnViewIsDeleting(views::View* observed_view) {
  if (view_observations_.IsObservingSource(observed_view)) {
    view_observations_.RemoveObservation(observed_view);
  }
  if (observed_view == host_contents_container_) {
    host_contents_container_ = nullptr;
  }
  std::erase(hidden_host_web_views_, observed_view);
}

std::vector<std::pair<Profile*, BrowserWindowInterface*>>
ZanWindowGroup::GetSurvivingMembers() const {
  std::vector<std::pair<Profile*, BrowserWindowInterface*>> out;
  for (const auto& [prof, member] : members_) {
    if (prof && member) {
      out.emplace_back(prof, member.get());
    }
  }
  return out;
}

base::DictValue ZanWindowGroup::BuildDebugState() const {
  base::DictValue out;
  out.Set("hostProfileId",
          host_ ? ProfileIdFor(host_->GetProfile()) : std::string());
  out.Set("activeProfileId", ProfileIdFor(active_profile_));
  out.Set("hostContentBounds", RectToDict(GetHostContentBoundsInScreen()));
  views::Widget* hw = GetHostWidget();
  base::ListValue member_list;
  for (const auto& [profile, member] : members_) {
    base::DictValue m;
    m.Set("profileId", ProfileIdFor(profile));
    m.Set("tabCount",
          member && member->GetTabStripModel()
              ? member->GetTabStripModel()->count()
              : 0);
    views::Widget* mw = WidgetForBrowser(member.get());
    m.Set("visible", mw ? mw->IsVisible() : false);
    m.Set("attachedToHost", IsMemberAttachedToHostPlatform(mw, hw));
    m.Set("bounds",
          RectToDict(mw ? mw->GetWindowBoundsInScreen() : gfx::Rect()));
    member_list.Append(std::move(m));
  }
  out.Set("members", std::move(member_list));
  return out;
}

// static
ZanWindowGroupManager* ZanWindowGroupManager::GetInstance() {
  static base::NoDestructor<ZanWindowGroupManager> instance;
  return instance.get();
}

ZanWindowGroupManager::ZanWindowGroupManager() {
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    browser_collection_observation_.Observe(collection);
  }
  EnsureProfileManagerObserved();
}

ZanWindowGroupManager::~ZanWindowGroupManager() = default;

void ZanWindowGroupManager::EnsureProfileManagerObserved() {
  ProfileManager* pm =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) {
    return;
  }
  if (!profile_manager_observation_.IsObserving()) {
    profile_manager_observation_.Observe(pm);
  }
  if (!profile_storage_observation_.IsObserving()) {
    profile_storage_observation_.Observe(&pm->GetProfileAttributesStorage());
  }
}

ZanWindowGroup* ZanWindowGroupManager::GetGroupForHost(
    BrowserWindowInterface* host) const {
  auto it = groups_.find(host);
  return it != groups_.end() ? it->second.get() : nullptr;
}

ZanWindowGroup* ZanWindowGroupManager::GetOrCreateGroup(
    BrowserWindowInterface* host) {
  if (!host) {
    return nullptr;
  }
  EnsureProfileManagerObserved();
  if (auto it = groups_.find(host); it != groups_.end()) {
    return it->second.get();
  }
  auto group = std::make_unique<ZanWindowGroup>(host);
  ZanWindowGroup* raw = group.get();
  groups_.emplace(host, std::move(group));
  return raw;
}

BrowserWindowInterface* ZanWindowGroupManager::GetHostForBrowser(
    BrowserWindowInterface* browser) const {
  if (!browser) {
    return nullptr;
  }
  if (const BrowserWindowInterface* host = GetHostForMemberBrowser(browser)) {
    auto* host_nc = const_cast<BrowserWindowInterface*>(host);
    return IsLiveAvailableHost(host_nc) ? host_nc : nullptr;
  }
  return IsLiveAvailableHost(browser) ? browser : nullptr;
}

BrowserWindowInterface* ZanWindowGroupManager::FindAnyHostWindow() const {
  BrowserWindowInterface* found = nullptr;
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    collection->ForEach(
        [&found](BrowserWindowInterface* b) {
          if (IsLiveAvailableHost(b)) {
            found = b;
            return false;
          }
          return true;
        },
        BrowserCollection::Order::kActivation);
  }
  return found;
}

std::vector<ZanWindowGroup*> ZanWindowGroupManager::GetGroupsForHostProfile(
    Profile* host_profile) const {
  std::vector<ZanWindowGroup*> out;
  if (!host_profile) {
    return out;
  }
  const Profile* target_orig = host_profile->GetOriginalProfile();
  for (const auto& [host, group] : groups_) {
    if (host && group && host->GetProfile() &&
        host->GetProfile()->GetOriginalProfile() == target_orig) {
      out.push_back(group.get());
    }
  }
  return out;
}

bool ZanWindowGroupManager::HasActiveMembersForHostProfile(
    Profile* host_profile) const {
  if (!host_profile) {
    return false;
  }
  const Profile* target_orig = host_profile->GetOriginalProfile();
  for (ZanWindowGroup* group : GetGroupsForHostProfile(host_profile)) {
    if (!group) {
      continue;
    }
    for (const auto& [m_prof, m_browser] : group->GetSurvivingMembers()) {
      if (!m_prof || !m_browser ||
          m_prof->GetOriginalProfile() == target_orig) {
        continue;
      }
      if (TabStripModel* mm = m_browser->GetTabStripModel();
          mm && !mm->empty()) {
        return true;
      }
    }
  }
  return false;
}

void ZanWindowGroupManager::RescueSurvivingMembersForHostProfile(
    Profile* host_profile) {
  for (ZanWindowGroup* group : GetGroupsForHostProfile(host_profile)) {
    if (group) {
      group->RescueSurvivingMembers();
    }
  }
}

base::CallbackListSubscription
ZanWindowGroupManager::RegisterActiveProfileChangedCallback(
    ActiveProfileChangedCallbackList::CallbackType callback) {
  return active_profile_changed_callbacks_.Add(std::move(callback));
}

void ZanWindowGroupManager::NotifyActiveProfileChanged(
    BrowserWindowInterface* host,
    Profile* active_profile) {
  active_profile_changed_callbacks_.Notify(host, active_profile);
}

void ZanWindowGroupManager::OnBrowserClosed(BrowserWindowInterface* browser) {
  if (!browser) {
    return;
  }
  if (IsRegularNonMemberHost(browser) &&
      IsProfileDeletionInFlight(browser->GetProfile())) {
    const std::string pid = ProfileIdFor(browser->GetProfile());
    if (!pid.empty()) {
      profiles_with_open_host_on_commit_.insert(pid);
    }
  }
  if (auto it = groups_.find(browser); it != groups_.end()) {
    it->second->OnBrowserClosed(browser);
    groups_.erase(it);
    UnregisterMemberBrowser(browser);
    UnregisterMemberShellPromoter(browser);
    return;
  }
  for (auto& [host, group] : groups_) {
    if (group) {
      group->OnBrowserClosed(browser);
    }
  }
  UnregisterMemberBrowser(browser);
  UnregisterMemberShellPromoter(browser);
}

void ZanWindowGroupManager::OnProfileMarkedForPermanentDeletion(
    Profile* profile) {
  if (!profile) {
    return;
  }
  const std::string pid = ProfileIdFor(profile);
  if (!pid.empty()) {
    if (HasRegularHostForProfile(pid)) {
      profiles_with_open_host_on_commit_.insert(pid);
    }
    GlobalProfileMigrationGate().MarkDeleting(pid);
  }
  RescueSurvivingMembersForHostProfile(profile);
}

void ZanWindowGroupManager::OnProfileManagerDestroying() {
  profiles_with_open_host_on_commit_.clear();
  profile_storage_observation_.Reset();
  profile_manager_observation_.Reset();
}

void ZanWindowGroupManager::OnProfileWillBeRemoved(
    const base::FilePath& profile_path) {
  const std::string pid = profile_path.BaseName().AsUTF8Unsafe();
  if (pid.empty()) {
    return;
  }
  const bool had_open_regular_host =
      profiles_with_open_host_on_commit_.erase(pid) > 0 ||
      HasRegularHostForProfile(pid);
  GlobalProfileMigrationGate().MarkDeleting(pid);
  GlobalTabPlacementHandoff().ClearProfile(pid);

  ProfileManager* pm =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  const base::FilePath guest_path = ProfileManager::GetGuestProfilePath();
  base::FilePath fallback_path;
  std::string store_fallback_pid;
  if (pm) {
    auto consider_fallback = [&](const base::FilePath& cand) {
      if (cand.empty() || cand == profile_path || cand == guest_path) {
        return;
      }
      ProfileAttributesEntry* e =
          pm->GetProfileAttributesStorage().GetProfileAttributesWithPath(cand);
      if (!e || e->IsOmitted()) {
        return;
      }
      const std::string cid = cand.BaseName().AsUTF8Unsafe();
      if (IsProfileIdDeletionInFlight(pm, cid, cand)) {
        return;
      }
      if (fallback_path.empty()) {
        fallback_path = cand;
      }
      if (store_fallback_pid.empty() && ZanSharedStore::IsSafeProfileId(cid)) {
        store_fallback_pid = cid;
      }
    };
    consider_fallback(pm->GetLastUsedProfileDir());
    for (ProfileAttributesEntry* entry :
         pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
      if (entry) {
        consider_fallback(entry->GetPath());
      }
    }
  }
  if (ZanSharedStore::IsSafeProfileId(pid)) {
    if (auto* store = ZanSharedStore::GetInstance()) {
      store->DeleteProfile(
          pid, /*origin_id=*/0,
          base::BindOnce([](bool ok, uint64_t, std::string, base::DictValue) {
            if (!ok) {
              OrphanReconcileNeeded() = true;
            }
          }),
          store_fallback_pid, /*permanent_profile_removal=*/true);
    }
  }
  if (had_open_regular_host && profile_path != guest_path) {
    EnsureSurvivingHostAfterRemoval(pm, pid, profile_path, fallback_path);
  }
}

void ZanWindowGroupManager::OnProfileAdded(const base::FilePath& profile_path) {
  const std::string pid = profile_path.BaseName().AsUTF8Unsafe();
  if (!pid.empty()) {
    profiles_with_open_host_on_commit_.erase(pid);
    GlobalProfileMigrationGate().ResetProfile(pid);
  }
}

}  // namespace zan
