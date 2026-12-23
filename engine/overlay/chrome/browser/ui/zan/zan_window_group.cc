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
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/unload_controller.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/contents_web_view.h"
#include "chrome/browser/ui/zan/zan_member_restore.h"
#include "chrome/browser/ui/zan/zan_empty_tab_policy.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/base_window.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/view.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"

#if BUILDFLAG(IS_WIN)
#include "chrome/browser/win/jumplist.h"
#include "ui/views/window/non_client_view.h"
#endif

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

[[maybe_unused]] bool HasNonPlaceholderTabs(TabStripModel* model) {
  if (!model) {
    return false;
  }
  for (int i = 0; i < model->count(); ++i) {
    if (!IsEmptyPlaceholderTab(model->GetWebContentsAt(i))) {
      return true;
    }
  }
  return false;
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
  SetHostContentHiddenByRouteD(host_, false);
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
  SetHostContentHiddenByRouteD(host_, !visible);
  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(host_);
  if (!bv) {
    return;
  }
#if BUILDFLAG(IS_WIN)
  bv->InvalidateLayout();
  if (views::Widget* hw = bv->GetWidget(); hw && hw->non_client_view()) {
    hw->non_client_view()->InvalidateLayout();
  }
#endif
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
    if (views::View* container = bv->contents_container()) {
      if (views::View* empty_canvas =
              container->GetViewByID(kZanEmptyCanvasViewId)) {
        empty_canvas->SetVisible(false);
      }
      if (views::View* empty_ntp =
              container->GetViewByID(kZanEmptyNtpHostViewId)) {
        empty_ntp->SetVisible(false);
      }
    }
    return;
  }

  for (views::View* v : hidden_host_web_views_) {
    if (v) {
      if (v != host_contents_container_ &&
          view_observations_.IsObservingSource(v)) {
        view_observations_.RemoveObservation(v);
      }
      auto* wv = views::AsViewClass<views::WebView>(v);
      content::WebContents* wc = wv ? wv->web_contents() : nullptr;
      if (ShouldShowHostWebViewOnRouteDRestore(wc != nullptr,
                                               IsEmptyPlaceholderTab(wc))) {
        v->SetVisible(true);
      }
    }
  }
  hidden_host_web_views_.clear();
  for (ContentsWebView* wv : bv->GetAllVisibleContentsWebViews()) {
    if (!wv) {
      continue;
    }
    content::WebContents* wc = wv->web_contents();
    if (ShouldShowHostWebViewOnRouteDRestore(wc != nullptr,
                                             IsEmptyPlaceholderTab(wc))) {
      wv->SetVisible(true);
    }
  }
  if (views::WebView* active_wv = bv->GetActiveContentsWebView()) {
    content::WebContents* wc = active_wv->web_contents();
    if (ShouldShowHostWebViewOnRouteDRestore(wc != nullptr,
                                             IsEmptyPlaceholderTab(wc))) {
      active_wv->SetVisible(true);
    }
  }
  if (views::View* container = bv->contents_container()) {
    container->InvalidateLayout();
  }
}

void ZanWindowGroup::SetActiveProfile(Profile* profile) {
  if (active_profile_ == profile) {
    return;
  }
  active_profile_ = profile;
  // Recompute the host toolbar and member bounds before showing the new owner.
  if (auto* view = BrowserView::GetBrowserViewForBrowser(host_)) {
    view->InvalidateLayout();
    if (auto* widget = view->GetWidget()) {
      widget->LayoutRootViewIfNecessary();
    }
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

BrowserWindowInterface* ZanWindowGroup::EnsureMember(
    Profile* member_profile,
    const GURL& initial_url) {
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
    return CanShowMemberBrowser(it->second.get()) ? it->second.get() : nullptr;
  }
  if (GetBrowserWindowCreationStatusForProfile(*member_profile) !=
      BrowserWindowInterface::CreationStatus::kOk) {
    return nullptr;
  }

  // Decided before the member exists: its creation would acknowledge a crash.
  // Planning after a crash may wait on the profile's prefs write.
  base::WeakPtr<ZanWindowGroup> alive = weak_factory_.GetWeakPtr();
  MemberRestorePlan restore_plan = PlanMemberRestore(member_profile);
  if (!alive || !host_ || members_.contains(member_profile)) {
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
    // The group restores the member itself (BeginMemberRestore below).
    params.should_trigger_session_restore = false;
    member = CreateBrowserWindow(std::move(params));
    if (member) {
      RegisterMemberBrowser(member, host_);
    }
  }
  if (!member || !member->GetTabStripModel()) {
    return nullptr;
  }
  // Before the first tab, which would otherwise acknowledge a crash while the
  // session is still unread.
  const bool restoring = restore_plan.restore;
  BeginMemberRestore(member, std::move(restore_plan));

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
    if (ShouldSeedRestoringMemberWithPlaceholder(initial_url.is_valid(),
                                                 restoring)) {
      std::unique_ptr<content::WebContents> wc = content::WebContents::Create(
          content::WebContents::CreateParams(member_profile));
      MarkAsEmptyPlaceholderTab(wc.get());
      member->GetTabStripModel()->AppendWebContents(std::move(wc),
                                                    /*foreground=*/true);
    } else {
      const GURL target =
          initial_url.is_valid() ? initial_url : GURL("about:blank");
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
                                 const GURL& initial_url) {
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
    SetActiveProfile(target_profile);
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

  BrowserWindowInterface* member = EnsureMember(target_profile, initial_url);
  if (!member) {
    return false;
  }

  if (BrowserWindowInterface* prev = active_member(); prev && prev != member) {
    HideMember(prev);
  } else if (active_profile_ == host_->GetProfile()) {
    SetHostContentVisible(false);
  }

  SetActiveProfile(target_profile);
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
    SetActiveProfile(host_->GetProfile());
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
    if (!profile || !member ||
        !HasNonPlaceholderTabs(member->GetTabStripModel())) {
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
        if (!IsEmptyPlaceholderTab(src_model->GetWebContentsAt(i))) {
          indices.push_back(i);
        }
      }
      if (!indices.empty()) {
        chrome::MoveTabsToExistingWindow(member, target, indices);
      }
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
          SetActiveProfile(host_->GetProfile());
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
      SetActiveProfile(host_->GetProfile());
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
        member && HasNonPlaceholderTabs(member->GetTabStripModel());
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
    SetHostContentHiddenByRouteD(host_, false);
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
        SetActiveProfile(host_->GetProfile());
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
    if (views::Widget* mw = WidgetForBrowser(member);
        mw && CanShowMemberBrowser(member)) {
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
#if BUILDFLAG(IS_WIN)
  JumpList::NotifyActiveProfileChanged(reinterpret_cast<uintptr_t>(host),
                                       active_profile,
                                       /*is_host_activation=*/false);
#endif
}

void ZanWindowGroupManager::OnBrowserActivated(
    BrowserWindowInterface* browser) {
#if BUILDFLAG(IS_WIN)
  if (!browser) {
    return;
  }
  const auto type = browser->GetType();
  if (type != BrowserWindowInterface::Type::TYPE_NORMAL &&
      type != BrowserWindowInterface::Type::TYPE_POPUP) {
    return;
  }
  const BrowserWindowInterface* host_const = GetHostForMemberBrowser(browser);
  BrowserWindowInterface* host =
      host_const ? const_cast<BrowserWindowInterface*>(host_const) : browser;
  Profile* effective_profile = browser->GetProfile();
  if (ZanWindowGroup* group = GetGroupForHost(host)) {
    if (group->active_profile()) {
      effective_profile = group->active_profile();
    }
  }
  JumpList::NotifyActiveProfileChanged(reinterpret_cast<uintptr_t>(host),
                                       effective_profile,
                                       /*is_host_activation=*/true);
#else
  (void)browser;
#endif
}

bool EnsureWindowGroupActiveProfile(BrowserWindowInterface* host,
                                    Profile* profile) {
  if (!host || !profile) {
    return false;
  }
  auto* mgr = ZanWindowGroupManager::GetInstance();
  ZanWindowGroup* group = mgr ? mgr->GetGroupForHost(host) : nullptr;
  if (!group) {
    return true;
  }
  if (group->active_profile() == profile) {
    return true;
  }
  return group->ShowProfile(profile, GURL());
}

bool IsJumpListNewTabTargetReady(BrowserWindowInterface* host,
                                 BrowserWindowInterface* target,
                                 Profile* profile) {
  if (!host || !target || !profile || host->IsDeleteScheduled() ||
      target->IsDeleteScheduled() || IsProfileDeletionInFlight(profile) ||
      !host->GetWindow() || !host->GetWindow()->IsVisible()) {
    return false;
  }
  auto* mgr = ZanWindowGroupManager::GetInstance();
  ZanWindowGroup* group = mgr ? mgr->GetGroupForHost(host) : nullptr;
  if (!group) {
    return host == target && target->GetProfile() == profile;
  }
  if (group->active_profile() != profile) {
    return false;
  }
  if (target == host) {
    return host->GetProfile() == profile && !group->active_member();
  }
  if (group->active_member() != target) {
    return false;
  }
  views::Widget* widget = group->GetActiveMemberWidget();
  return widget && !widget->IsClosed() && widget->IsVisible();
}

void ZanWindowGroupManager::OnBrowserClosed(BrowserWindowInterface* browser) {
  DropMemberRestore(browser);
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
    ForgetFaviconScope("p:" + pid);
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
