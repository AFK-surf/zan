#include "chrome/browser/ui/zan/zan_profile_gate.h"

#include <utility>

namespace zan {

ProfileMigrationGate::ProfileMigrationGate() = default;
ProfileMigrationGate::~ProfileMigrationGate() = default;

void ProfileMigrationGate::OnStoreRead(const std::string& profile_id,
                                       const std::string& global_status,
                                       const std::string& profile_status) {
  if (profile_id.empty()) {
    return;
  }

  auto it = states_.find(profile_id);
  const ProfileMigrationState current =
      it != states_.end() ? it->second : ProfileMigrationState::kUnchecked;

  if (current == ProfileMigrationState::kDeleting) {
    return;
  }

  const bool global_ok =
      (global_status == "ok" || global_status == "not_found");
  const bool profile_ok =
      (profile_status == "ok" || profile_status == "not_found");

  states_[profile_id] = (global_ok && profile_ok)
                            ? ProfileMigrationState::kReady
                            : ProfileMigrationState::kFailedRetryable;
}

void ProfileMigrationGate::MarkDeleting(const std::string& profile_id) {
  if (profile_id.empty()) {
    return;
  }
  states_[profile_id] = ProfileMigrationState::kDeleting;
}

void ProfileMigrationGate::ResetProfile(const std::string& profile_id) {
  if (profile_id.empty()) {
    return;
  }
  states_.erase(profile_id);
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

}  // namespace zan
