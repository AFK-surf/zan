#include "chrome/browser/ui/zan/zan_profile_gate.h"

#include <utility>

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

  auto it = states_.find(profile_id);
  const ProfileMigrationState current =
      it != states_.end() ? it->second : ProfileMigrationState::kUnchecked;

  if (current == ProfileMigrationState::kDeleting) {
    return StoreReadAction::kNone;
  }

  const bool global_ok =
      (global_status == "ok" || global_status == "not_found");

  if (!global_ok) {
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
    states_[profile_id] = ProfileMigrationState::kFailedRetryable;
    return StoreReadAction::kNone;
  }

  if (current == ProfileMigrationState::kReady ||
      current == ProfileMigrationState::kMigrating) {
    return StoreReadAction::kNone;
  }

  states_[profile_id] = ProfileMigrationState::kMigrating;
  migration_tokens_[profile_id] = next_migration_token_++;
  return StoreReadAction::kStartLegacyMigration;
}

void ProfileMigrationGate::OnNoLegacyData(const std::string& profile_id,
                                          uint64_t token) {
  if (profile_id.empty()) {
    return;
  }
  if (token != 0 && !IsMigrationTokenActive(profile_id, token)) {
    return;
  }
  auto it = states_.find(profile_id);
  if (it != states_.end() && it->second == ProfileMigrationState::kMigrating) {
    it->second = ProfileMigrationState::kReady;
    migration_tokens_.erase(profile_id);
  }
}

void ProfileMigrationGate::OnMigrationFinished(const std::string& profile_id,
                                               bool success,
                                               uint64_t token) {
  if (profile_id.empty()) {
    return;
  }
  if (token != 0 && !IsMigrationTokenActive(profile_id, token)) {
    return;
  }
  auto it = states_.find(profile_id);
  if (it != states_.end() && it->second == ProfileMigrationState::kDeleting) {
    migration_tokens_.erase(profile_id);
    return;
  }
  states_[profile_id] = success ? ProfileMigrationState::kReady
                                : ProfileMigrationState::kFailedRetryable;
  migration_tokens_.erase(profile_id);
}

void ProfileMigrationGate::MarkDeleting(const std::string& profile_id) {
  if (profile_id.empty()) {
    return;
  }
  states_[profile_id] = ProfileMigrationState::kDeleting;
  migration_tokens_.erase(profile_id);
}

void ProfileMigrationGate::ResetProfile(const std::string& profile_id) {
  if (profile_id.empty()) {
    return;
  }
  states_.erase(profile_id);
  migration_tokens_.erase(profile_id);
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

uint64_t ProfileMigrationGate::current_migration_token(
    const std::string& profile_id) const {
  auto it = migration_tokens_.find(profile_id);
  return it != migration_tokens_.end() ? it->second : 0;
}

bool ProfileMigrationGate::IsMigrationTokenActive(
    const std::string& profile_id,
    uint64_t token) const {
  if (profile_id.empty() || token == 0) {
    return false;
  }
  if (state(profile_id) != ProfileMigrationState::kMigrating) {
    return false;
  }
  auto it = migration_tokens_.find(profile_id);
  return it != migration_tokens_.end() && it->second == token;
}

ProfileMigrationGate& GlobalProfileMigrationGate() {
  static ProfileMigrationGate* gate = new ProfileMigrationGate();
  return *gate;
}

TabPlacementHandoff::TabPlacementHandoff() = default;
TabPlacementHandoff::~TabPlacementHandoff() = default;

void TabPlacementHandoff::Stash(const std::string& profile_id,
                                int tab_id,
                                std::string space_id,
                                std::string folder_id,
                                std::string essential_id,
                                std::string pinned_url) {
  if (profile_id.empty() || tab_id <= 0) {
    return;
  }
  entries_[{profile_id, tab_id}] =
      Entry{std::move(space_id), std::move(folder_id),
            std::move(essential_id), std::move(pinned_url)};
}

bool TabPlacementHandoff::Take(const std::string& profile_id,
                               int tab_id,
                               std::string* space_id_out,
                               std::string* folder_id_out,
                               std::string* essential_id_out,
                               std::string* pinned_url_out) {
  if (profile_id.empty() || tab_id <= 0) {
    return false;
  }
  auto it = entries_.find({profile_id, tab_id});
  if (it == entries_.end()) {
    return false;
  }
  if (space_id_out) {
    *space_id_out = std::move(it->second.space_id);
  }
  if (folder_id_out) {
    *folder_id_out = std::move(it->second.folder_id);
  }
  if (essential_id_out) {
    *essential_id_out = std::move(it->second.essential_id);
  }
  if (pinned_url_out) {
    *pinned_url_out = std::move(it->second.pinned_url);
  }
  entries_.erase(it);
  return true;
}

void TabPlacementHandoff::ClearProfile(const std::string& profile_id) {
  if (profile_id.empty()) {
    return;
  }
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (it->first.first == profile_id) {
      it = entries_.erase(it);
    } else {
      ++it;
    }
  }
}

void TabPlacementHandoff::ClearAll() {
  entries_.clear();
}

TabPlacementHandoff& GlobalTabPlacementHandoff() {
  static TabPlacementHandoff* handoff = new TabPlacementHandoff();
  return *handoff;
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
