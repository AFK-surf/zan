#include "chrome/browser/ui/zan/zan_window_group.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/contents_web_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_profile_delete.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"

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

}  // namespace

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
  // Never attach a new member window onto a host whose deletion is in flight,
  // nor attach a member belonging to a Profile currently being deleted.
  if (GlobalProfileDeleteCoordinator().IsExcluded(
          ProfileIdFor(host_->GetProfile())) ||
      GlobalProfileDeleteCoordinator().IsExcluded(
          ProfileIdFor(member_profile))) {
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
    BrowserWindowCreateParams params(member_profile,
                                     /*from_user_gesture=*/true);
    params.can_resize = false;
    params.can_maximize = false;
    params.can_fullscreen = false;
    const gfx::Rect initial_bounds = GetHostContentBoundsInScreen();
    if (!initial_bounds.IsEmpty()) {
      params.initial_bounds = initial_bounds;
    }
    member = CreateBrowserWindow(std::move(params));
    if (member) {
      RegisterMemberBrowser(member);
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

  if (member->GetTabStripModel()->empty()) {
    const GURL target =
        initial_url.is_valid() ? initial_url : GURL("about:blank");
    chrome::AddTabAt(member, target, -1, /*foreground=*/true);
  }

  const gfx::Rect bounds = GetHostContentBoundsInScreen();
  if (!bounds.IsEmpty()) {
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
    active_profile_ = target_profile;
    SetHostContentVisible(true);
    host_widget->Activate();
    ZanWindowGroupManager::GetInstance()->NotifyActiveProfileChanged(
        host_, active_profile_);
    return true;
  }

  // Block switching an OTR/Guest host onto a member Profile, or any host onto
  // a member Profile once either host or target Profile has entered deletion
  // (covering both sync and async LoadProfileByPath callbacks).
  if (!host_->GetProfile() || host_->GetProfile()->IsOffTheRecord() ||
      host_->GetProfile()->IsGuestSession() ||
      target_profile->IsOffTheRecord() || target_profile->IsGuestSession() ||
      GlobalProfileDeleteCoordinator().IsExcluded(
          ProfileIdFor(host_->GetProfile())) ||
      GlobalProfileDeleteCoordinator().IsExcluded(
          ProfileIdFor(target_profile))) {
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

  active_profile_ = target_profile;
  if (views::Widget* mw = WidgetForBrowser(member)) {
    const gfx::Rect bounds = GetHostContentBoundsInScreen();
    if (!bounds.IsEmpty()) {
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

std::vector<std::pair<Profile*, BrowserWindowInterface*>>
ZanWindowGroup::GetSurvivingMembers() const {
  std::vector<std::pair<Profile*, BrowserWindowInterface*>> out;
  out.reserve(members_.size());
  for (const auto& [profile, member] : members_) {
    if (profile && member && (!host_ || profile != host_->GetProfile())) {
      out.emplace_back(profile, member.get());
    }
  }
  return out;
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
    SyncMemberWindowBoundsPlatform(mw, hw, bounds);
  }
}

void ZanWindowGroup::DestroyAllMembers() {
  std::vector<BrowserWindowInterface*> to_close;
  to_close.reserve(members_.size());
  for (auto& [profile, member] : members_) {
    if (member) {
      to_close.push_back(member.get());
    }
  }
  members_.clear();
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
    host_widget_observation_.Reset();
    DestroyAllMembers();
    host_ = nullptr;
    active_profile_ = nullptr;
    return;
  }
  for (auto it = members_.begin(); it != members_.end(); ++it) {
    if (it->second == browser) {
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
  SyncActiveMemberBounds();
}

void ZanWindowGroup::OnWidgetVisibilityChanged(views::Widget* widget,
                                               bool visible) {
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
  view_observations_.RemoveAllObservations();
  hidden_host_web_views_.clear();
  host_contents_container_ = nullptr;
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
}

ZanWindowGroupManager::~ZanWindowGroupManager() = default;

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
  // Match by GetOriginalProfile() so Incognito/OTR hosts closed by Chromium's
  // CloseAllBrowsersWithProfile(match_original_profile=true) are never missed.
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
      // Block deleting a host while ANY attached non-target member still holds
      // live tabs, even if that member has an in-flight (still cancellable)
      // deletion.
      if (TabStripModel* mm = m_browser->GetTabStripModel();
          mm && !mm->empty()) {
        return true;
      }
    }
  }
  return false;
}

void ZanWindowGroupManager::CloseProfileMembersAcrossAllGroups(
    Profile* target_profile) {
  if (!target_profile) {
    return;
  }
  for (auto& [host, group] : groups_) {
    if (group) {
      group->CloseProfileMember(target_profile);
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
  if (auto it = groups_.find(browser); it != groups_.end()) {
    it->second->OnBrowserClosed(browser);
    groups_.erase(it);
    UnregisterMemberBrowser(browser);
    return;
  }
  for (auto& [host, group] : groups_) {
    if (group) {
      group->OnBrowserClosed(browser);
    }
  }
  UnregisterMemberBrowser(browser);
}

}  // namespace zan
