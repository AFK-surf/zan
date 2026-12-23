#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_GATE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_GATE_H_

#include <cstdint>
#include <map>
#include <string>
#include <utility>

namespace zan {

enum class ProfileMigrationState {
  // Legacy LocalStorage has not yet been inspected for this Profile.
  kUnchecked,
  // Legacy LocalStorage read and/or migration writes are currently in flight.
  kMigrating,
  // Profile JSON is healthy on disk, or confirmed no legacy data exists, or
  // legacy migration succeeded cleanly. Profile-scoped mutations are allowed.
  kReady,
  // Global/Profile file is unreadable or migration failed. Profile-scoped
  // mutations are blocked until a subsequent healthy store read retries.
  kFailedRetryable,
  // Profile has committed permanent deletion in Chromium. Blocks all late
  // mutations, legacy migrations, and new member attachments until removed or
  // explicitly reset on profile creation.
  kDeleting,
};

enum class StoreReadAction {
  kNone,
  kStartLegacyMigration,
};

// Pure C++20 per-Profile persistence & legacy-migration readiness state machine.
class ProfileMigrationGate {
 public:
  ProfileMigrationGate();
  ~ProfileMigrationGate();

  StoreReadAction OnStoreRead(const std::string& profile_id,
                              const std::string& global_status,
                              const std::string& profile_status);

  void OnNoLegacyData(const std::string& profile_id, uint64_t token = 0);
  void OnMigrationFinished(const std::string& profile_id,
                           bool success,
                           uint64_t token = 0);
  void MarkDeleting(const std::string& profile_id);
  void ResetProfile(const std::string& profile_id);

  bool IsWritable(const std::string& profile_id) const;
  ProfileMigrationState state(const std::string& profile_id) const;
  uint64_t current_migration_token(const std::string& profile_id) const;
  bool IsMigrationTokenActive(const std::string& profile_id,
                              uint64_t token) const;

 private:
  std::map<std::string, ProfileMigrationState> states_;
  std::map<std::string, uint64_t> migration_tokens_;
  uint64_t next_migration_token_ = 1;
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

// Deterministic Space ID mapping for legacy v0.3.3 LocalStorage imports.
std::string RemapLegacySpaceId(const std::string& profile_id,
                               const std::string& legacy_space_id);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_GATE_H_
