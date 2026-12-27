#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_GATE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_GATE_H_

#include <map>
#include <string>
#include <utility>

namespace zan {

enum class ProfileMigrationState {
  // Store read has not yet completed for this Profile.
  kUnchecked,
  // Store is healthy on disk (or absent on a fresh Profile). Profile-scoped
  // mutations are allowed.
  kReady,
  // Global/Profile file is unreadable. Profile-scoped mutations are blocked
  // until a subsequent healthy store read succeeds.
  kFailedRetryable,
  // Profile has committed permanent deletion in Chromium. Blocks all late
  // mutations and new member attachments until removed or explicitly reset on
  // profile creation.
  kDeleting,
};

// Pure C++20 per-Profile persistence readiness state machine.
class ProfileMigrationGate {
 public:
  ProfileMigrationGate();
  ~ProfileMigrationGate();

  void OnStoreRead(const std::string& profile_id,
                   const std::string& global_status,
                   const std::string& profile_status);

  void MarkDeleting(const std::string& profile_id);
  void ResetProfile(const std::string& profile_id);

  bool IsWritable(const std::string& profile_id) const;
  ProfileMigrationState state(const std::string& profile_id) const;

 private:
  std::map<std::string, ProfileMigrationState> states_;
};

// Process-wide ProfileMigrationGate singleton shared by sidebar & window groups.
ProfileMigrationGate& GlobalProfileMigrationGate();

// Pure C++20 transient handoff table preserving exact per-tab (Space, Folder)
// ownership keyed by (profile_id, tab_id) across cross-host MoveTabsToExistingWindow
// transfers (including multiple tabs with identical URLs).
class TabPlacementHandoff {
 public:
  struct Entry {
    std::string space_id;
    std::string folder_id;
    // The Favorite a tab is, and the page it is pinned to.
    std::string essential_id;
    std::string pinned_url;
  };

  TabPlacementHandoff();
  ~TabPlacementHandoff();

  void Stash(const std::string& profile_id,
             int tab_id,
             std::string space_id,
             std::string folder_id,
             std::string essential_id = std::string(),
             std::string pinned_url = std::string());
  bool Take(const std::string& profile_id,
            int tab_id,
            std::string* space_id_out,
            std::string* folder_id_out,
            std::string* essential_id_out = nullptr,
            std::string* pinned_url_out = nullptr);
  void ClearProfile(const std::string& profile_id);
  void ClearAll();
  size_t size() const { return entries_.size(); }

 private:
  std::map<std::pair<std::string, int>, Entry> entries_;
};

TabPlacementHandoff& GlobalTabPlacementHandoff();

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_GATE_H_
