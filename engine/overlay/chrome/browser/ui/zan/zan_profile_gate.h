#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_GATE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_GATE_H_

#include <cstdint>
#include <map>
#include <string>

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
  // Profile is actively being deleted or scheduled for removal: block ALL
  // writes AND suppress legacy LocalStorage migration so deleted data can
  // never be resurrected by late reads/writes.
  kDeleting,
};

enum class StoreReadAction {
  kNone,
  kStartLegacyMigration,
};

// Pure C++20 per-Profile persistence & legacy-migration readiness state machine.
// Guarantees:
// 1. Fresh Profiles with no legacy data transition kUnchecked -> kMigrating ->
//    kReady and STAY kReady when global-only writes (e.g. createSpace) trigger
//    subsequent reads where profileStatus is still "not_found".
// 2. Corrupt global.json or failed migration writes stay in kFailedRetryable
//    so user actions can NEVER create a bare profiles/<id>.json that seals off
//    recovery on a subsequent read or restart.
// 3. In-flight migration (kMigrating) is never duplicated by concurrent windows
//    or store broadcasts triggered by the global step before profile finishes.
class ProfileMigrationGate {
 public:
  ProfileMigrationGate();
  ~ProfileMigrationGate();

  StoreReadAction OnStoreRead(const std::string& profile_id,
                              const std::string& global_status,
                              const std::string& profile_status);

  void OnNoLegacyData(const std::string& profile_id);
  void OnMigrationFinished(const std::string& profile_id, bool success);
  // Blocks all writes and legacy migration scans while deletion is in flight
  // or committed. Call CancelDeletion() if deletion is aborted (e.g. user
  // clicked Stay on beforeunload), or ResetProfile() once a fresh profile is
  // later created with the same ID.
  void MarkDeleting(const std::string& profile_id);
  void CancelDeletion(const std::string& profile_id);
  void ResetProfile(const std::string& profile_id);

  bool IsWritable(const std::string& profile_id) const;
  bool IsMigrating(const std::string& profile_id) const;
  uint64_t ActiveMigrationToken(const std::string& profile_id) const;
  bool IsMigrationTokenActive(const std::string& profile_id,
                              uint64_t token) const;
  ProfileMigrationState state(const std::string& profile_id) const;

 private:
  uint64_t next_migration_token_ = 1;
  std::map<std::string, ProfileMigrationState> states_;
  std::map<std::string, ProfileMigrationState> pre_delete_states_;
  std::map<std::string, uint64_t> active_migration_tokens_;
};

// Deterministic Space ID mapping for legacy v0.3.3 LocalStorage imports.
// "Default" preserves its original Space IDs ("work", "life", "lab"), while
// non-Default Profiles receive a stable profile-scoped ID ("<profileId>::<id>")
// so multi-Profile migrations never collide in either order and stay idempotent.
std::string RemapLegacySpaceId(const std::string& profile_id,
                               const std::string& legacy_space_id);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_GATE_H_
