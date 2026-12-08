#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_GROUP_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_GROUP_H_

#include <memory>
#include <set>
#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/containers/flat_map.h"
#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager_observer.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget_observer.h"
#include "url/gurl.h"

class BrowserWindowInterface;
class Profile;
class ProfileManager;

namespace views {
class View;
class Widget;
}  // namespace views

namespace zan {

// Platform hooks implemented in zan_window_group_mac.mm /
// zan_window_group_win.cc. Returns false if OS-level parenting failed so the
// caller can abort before hiding the host viewport.
bool AttachAndConfigureMemberWindowPlatform(views::Widget* member_widget,
                                            views::Widget* host_widget);
void SyncMemberWindowBoundsPlatform(views::Widget* member_widget,
                                    views::Widget* host_widget,
                                    const gfx::Rect& bounds_in_screen);
bool IsMemberAttachedToHostPlatform(views::Widget* member_widget,
                                    views::Widget* host_widget);
void DetachMemberWindowPlatform(views::Widget* member_widget,
                                views::Widget* host_widget);

#if BUILDFLAG(IS_MAC)
// Wraps macOS App Menu "Settings..." (`IDC_OPTIONS` / `showPreferences:`) with
// a target that delegates `validateUserInterfaceItem:` to `AppController` (so
// popups, modals, and 0-window states keep identical M159 enablement) while
// routing Cmd+, and menu clicks on key Host/Member normal windows through
// `zan::TryHandleBrowserShortcut(..., IDC_OPTIONS)` to open the owning Host's
// native Settings overlay.
void EnsureMacSettingsMenuRouting();
#endif

// Shared reconciliation retry flag set when ZanSharedStore::DeleteProfile fails
// on permanent removal and cleared by ZanInvarSidebar::MaybeReconcileOrphanedProfiles.
bool& OrphanReconcileNeeded();

// Native Chromium single-source-of-truth profile deletion queries:
// - Committed: irreversible deletion (`kDeleting` or `MARKED` on disk).
// - InFlight: Committed OR Chromium currently holds a
//   `ProfileKeepAliveOrigin::kProfileDeletionProcess` keep-alive (covering
//   cancellable `SCHEDULING` from BOTH Zan Settings and native Profile Picker;
//   on Stay/cancel Chromium's `~ScopedProfileKeepAlive` releases the keep-alive
//   via a posted UI task under `kDestroyProfileOnBrowserClose`, and ordinary
//   manual window closes never acquire it).
bool IsProfileDeletionCommitted(const std::string& profile_id,
                                const base::FilePath& profile_path);
bool IsProfileIdDeletionInFlight(ProfileManager* pm,
                                 const std::string& profile_id,
                                 const base::FilePath& profile_path);
bool IsProfileDeletionInFlight(const Profile* profile);
bool HasRegularHostForProfile(const std::string& profile_id);
bool HasSurvivingRegularHost(const std::string& excluding_profile_id);
void EnsureSurvivingHostWindowForProfile(const std::string& deleted_pid,
                                         Profile* survivor);
void EnsureSurvivingHostAfterRemoval(ProfileManager* pm,
                                     const std::string& deleted_pid,
                                     const base::FilePath& deleted_path,
                                     const base::FilePath& fallback_path);

// Route D single-window multi-Profile container:
// One top-level host Browser owns the sole ZanShellView sidebar, while
// lazily-created member Browsers for other Profiles are reparented as
// frameless child Widgets aligned 1:1 to the host's content container.
class ZanWindowGroup : public views::WidgetObserver,
                       public views::ViewObserver {
 public:
  explicit ZanWindowGroup(BrowserWindowInterface* host);
  ZanWindowGroup(const ZanWindowGroup&) = delete;
  ZanWindowGroup& operator=(const ZanWindowGroup&) = delete;
  ~ZanWindowGroup() override;

  BrowserWindowInterface* host() const { return host_; }
  Profile* active_profile() const { return active_profile_; }
  BrowserWindowInterface* active_member() const;
  views::Widget* GetActiveMemberWidget() const;

  bool ShowProfile(Profile* target_profile,
                   const GURL& initial_url,
                   bool is_untrusted_launch = false);
  bool OpenUrlInProfile(Profile* target_profile,
                        const GURL& url,
                        bool is_untrusted_launch,
                        bool open_in_background = false,
                        int* out_tab_id = nullptr);
  bool CloseProfileMember(Profile* target_profile);
  void RescueSurvivingMembers();
  void OnBrowserClosed(BrowserWindowInterface* browser);
  std::vector<std::pair<Profile*, BrowserWindowInterface*>>
  GetSurvivingMembers() const;
  base::DictValue BuildDebugState() const;

  // views::WidgetObserver:
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override;
  void OnWidgetDestroying(views::Widget* widget) override;

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

 private:
  views::Widget* GetHostWidget() const;
  gfx::Rect GetHostContentBoundsInScreen() const;
  BrowserWindowInterface* EnsureMember(Profile* member_profile,
                                       const GURL& initial_url,
                                       bool is_untrusted_launch = false);
  void SyncActiveMemberBounds();
  void HideMember(BrowserWindowInterface* member);
  void SetHostContentVisible(bool visible);
  void DestroyAllMembers();

  raw_ptr<BrowserWindowInterface> host_ = nullptr;
  raw_ptr<Profile> active_profile_ = nullptr;
  bool host_was_deleting_ = false;
  bool syncing_member_bounds_ = false;
  raw_ptr<views::View> host_contents_container_ = nullptr;
  std::vector<raw_ptr<views::View>> hidden_host_web_views_;
  base::flat_map<Profile*, raw_ptr<BrowserWindowInterface>> members_;
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      host_widget_observation_{this};
  base::ScopedMultiSourceObservation<views::Widget, views::WidgetObserver>
      member_widget_observations_{this};
  base::ScopedMultiSourceObservation<views::View, views::ViewObserver>
      view_observations_{this};
};

// Process-wide registry mapping each top-level host Browser to its
// ZanWindowGroup. Zero overhead when single-Profile (groups are created lazily
// on first ShowProfile call for a host).
class ZanWindowGroupManager : public BrowserCollectionObserver,
                              public ProfileManagerObserver,
                              public ProfileAttributesStorage::Observer {
 public:
  using ActiveProfileChangedCallbackList =
      base::RepeatingCallbackList<void(BrowserWindowInterface*, Profile*)>;

  static ZanWindowGroupManager* GetInstance();

  void EnsureProfileManagerObserved();
  ZanWindowGroup* GetGroupForHost(BrowserWindowInterface* host) const;
  ZanWindowGroup* GetOrCreateGroup(BrowserWindowInterface* host);
  BrowserWindowInterface* GetHostForBrowser(
      BrowserWindowInterface* browser) const;
  BrowserWindowInterface* FindAnyHostWindow() const;
  std::vector<ZanWindowGroup*> GetGroupsForHostProfile(
      Profile* host_profile) const;
  bool HasActiveMembersForHostProfile(Profile* host_profile) const;
  void RescueSurvivingMembersForHostProfile(Profile* host_profile);
  base::CallbackListSubscription RegisterActiveProfileChangedCallback(
      ActiveProfileChangedCallbackList::CallbackType callback);
  void NotifyActiveProfileChanged(BrowserWindowInterface* host,
                                  Profile* active_profile);

  // BrowserCollectionObserver:
  void OnBrowserClosed(BrowserWindowInterface* browser) override;

  // ProfileManagerObserver:
  void OnProfileMarkedForPermanentDeletion(Profile* profile) override;
  void OnProfileManagerDestroying() override;

  // ProfileAttributesStorage::Observer:
  void OnProfileWillBeRemoved(const base::FilePath& profile_path) override;
  using ProfileManagerObserver::OnProfileAdded;
  void OnProfileAdded(const base::FilePath& profile_path) override;

 private:
  friend class base::NoDestructor<ZanWindowGroupManager>;
  ZanWindowGroupManager();
  ~ZanWindowGroupManager() override;

  base::flat_map<BrowserWindowInterface*, std::unique_ptr<ZanWindowGroup>>
      groups_;
  std::set<std::string> profiles_with_open_host_on_commit_;
  ActiveProfileChangedCallbackList active_profile_changed_callbacks_;
  base::ScopedObservation<GlobalBrowserCollection, BrowserCollectionObserver>
      browser_collection_observation_{this};
  base::ScopedObservation<ProfileManager, ProfileManagerObserver>
      profile_manager_observation_{this};
  base::ScopedObservation<ProfileAttributesStorage,
                          ProfileAttributesStorage::Observer>
      profile_storage_observation_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_GROUP_H_
