#include "chrome/browser/ui/zan/zan_profile_gate.h"

namespace zan {

ProfileMigrationGate::ProfileMigrationGate() = default;
ProfileMigrationGate::~ProfileMigrationGate() = default;

StoreReadAction ProfileMigrationGate::OnStoreRead(
    const std::string& profile_id,
    const std::string& global_status,
    const std::string& profile_status) {
  if (profile_id.empty()) {
    return StoreReadAction::kNone;
  }

  const bool global_ok =
      (global_status == "ok" || global_status == "not_found");
  auto it = states_.find(profile_id);
  const ProfileMigrationState current =
      it != states_.end() ? it->second : ProfileMigrationState::kUnchecked;

  if (!global_ok) {
    // Block all Profile-scoped writes whenever global.json is unreadable/corrupt
    // (even if profiles/<id>.json already exists) until global.json recovers.
    if (current != ProfileMigrationState::kMigrating) {
      states_[profile_id] = ProfileMigrationState::kFailedRetryable;
    }
    return StoreReadAction::kNone;
  }

  if (profile_status == "ok") {
    states_[profile_id] = ProfileMigrationState::kReady;
    return StoreReadAction::kNone;
  }

  if (profile_status != "not_found") {
    // Profile JSON is corrupt or unreadable: block mutations so we never
    // overwrite a damaged file with an empty payload.
    states_[profile_id] = ProfileMigrationState::kFailedRetryable;
    return StoreReadAction::kNone;
  }

  if (current == ProfileMigrationState::kReady ||
      current == ProfileMigrationState::kMigrating) {
    // Already verified fresh (e.g. after createSpace wrote global.json only)
    // or migration is already in flight (e.g. WriteGlobal broadcast fired
    // before WriteProfile completed).
    return StoreReadAction::kNone;
  }

  // Either kUnchecked or kFailedRetryable with healthy global.json: start (or
  // retry) the one-shot legacy LocalStorage check.
  states_[profile_id] = ProfileMigrationState::kMigrating;
  return StoreReadAction::kStartLegacyMigration;
}

void ProfileMigrationGate::OnNoLegacyData(const std::string& profile_id) {
  if (profile_id.empty()) {
    return;
  }
  auto it = states_.find(profile_id);
  if (it != states_.end() && it->second == ProfileMigrationState::kMigrating) {
    it->second = ProfileMigrationState::kReady;
  }
}

void ProfileMigrationGate::OnMigrationFinished(const std::string& profile_id,
                                               bool success) {
  if (profile_id.empty()) {
    return;
  }
  states_[profile_id] = success ? ProfileMigrationState::kReady
                                : ProfileMigrationState::kFailedRetryable;
}

bool ProfileMigrationGate::IsWritable(const std::string& profile_id) const {
  return state(profile_id) == ProfileMigrationState::kReady;
}

ProfileMigrationState ProfileMigrationGate::state(
    const std::string& profile_id) const {
  if (profile_id.empty()) {
    return ProfileMigrationState::kUnchecked;
  }
  auto it = states_.find(profile_id);
  return it != states_.end() ? it->second : ProfileMigrationState::kUnchecked;
}

std::string RemapLegacySpaceId(const std::string& profile_id,
                               const std::string& legacy_space_id) {
  if (legacy_space_id.empty()) {
    return std::string();
  }
  if (profile_id.empty() || profile_id == "Default") {
    return legacy_space_id;
  }
  const std::string prefix = profile_id + "::";
  if (legacy_space_id.size() >= prefix.size() &&
      legacy_space_id.compare(0, prefix.size(), prefix) == 0) {
    return legacy_space_id;
  }
  return prefix + legacy_space_id;
}

}  // namespace zan
