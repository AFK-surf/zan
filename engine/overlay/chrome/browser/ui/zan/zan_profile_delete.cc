#include "chrome/browser/ui/zan/zan_profile_delete.h"

namespace zan {

ProfileDeleteDecision::ProfileDeleteDecision() = default;
ProfileDeleteDecision::ProfileDeleteDecision(const ProfileDeleteDecision&) =
    default;
ProfileDeleteDecision& ProfileDeleteDecision::operator=(
    const ProfileDeleteDecision&) = default;
ProfileDeleteDecision::ProfileDeleteDecision(ProfileDeleteDecision&&) = default;
ProfileDeleteDecision& ProfileDeleteDecision::operator=(
    ProfileDeleteDecision&&) = default;
ProfileDeleteDecision::~ProfileDeleteDecision() = default;

ProfileDeleteCoordinator::ProfileDeleteCoordinator() = default;
ProfileDeleteCoordinator::~ProfileDeleteCoordinator() = default;

ProfileDeleteDecision ProfileDeleteCoordinator::TryBeginDelete(
    const std::string& target_profile_id,
    const std::vector<std::string>& all_profile_ids,
    const std::set<std::string>& live_host_profile_ids) {
  ProfileDeleteDecision out;
  if (target_profile_id.empty()) {
    out.error = "missing_profile_id";
    return out;
  }

  // Auto-prune committed_deleted_ entries once Chromium has finished removing
  // them from ProfileAttributesStorage so a future profile reusing the same
  // directory name is never blocked.
  std::set<std::string> present_ids(all_profile_ids.begin(),
                                    all_profile_ids.end());
  for (auto it = committed_deleted_.begin(); it != committed_deleted_.end();) {
    if (!present_ids.contains(*it)) {
      it = committed_deleted_.erase(it);
    } else {
      ++it;
    }
  }

  bool found_target = false;
  std::vector<std::string> surviving_candidates;
  for (const std::string& pid : all_profile_ids) {
    if (pid.empty() || committed_deleted_.contains(pid)) {
      continue;
    }
    if (pid == target_profile_id) {
      found_target = true;
      continue;
    }
    if (!in_flight_survivors_.contains(pid)) {
      surviving_candidates.push_back(pid);
    }
  }

  if (in_flight_survivors_.contains(target_profile_id) ||
      committed_deleted_.contains(target_profile_id)) {
    out.error = "delete_in_progress";
    return out;
  }
  if (!found_target) {
    out.error = "profile_not_found";
    return out;
  }
  if (surviving_candidates.empty()) {
    out.error = "cannot_delete_last_profile";
    return out;
  }
  if (IsPinnedSurvivor(target_profile_id)) {
    out.error = "profile_pinned_as_survivor";
    return out;
  }

  // Prefer a surviving Profile that already hosts a live top-level window
  // (preferring "Default" among live hosts) so we avoid spawning redundant
  // replacement windows when another surviving host window is already open.
  std::string live_survivor;
  for (const std::string& cid : surviving_candidates) {
    if (live_host_profile_ids.contains(cid)) {
      if (cid == "Default") {
        live_survivor = cid;
        break;
      }
      if (live_survivor.empty()) {
        live_survivor = cid;
      }
    }
  }

  if (!live_survivor.empty()) {
    out.surviving_profile_id = live_survivor;
    out.needs_host_handoff = false;
  } else {
    std::string chosen = surviving_candidates.front();
    for (const std::string& cid : surviving_candidates) {
      if (cid == "Default") {
        chosen = cid;
        break;
      }
    }
    out.surviving_profile_id = std::move(chosen);
    out.needs_host_handoff = true;
  }

  in_flight_survivors_[target_profile_id] = out.surviving_profile_id;
  out.allowed = true;
  return out;
}

void ProfileDeleteCoordinator::FinishDelete(
    const std::string& target_profile_id) {
  in_flight_survivors_.erase(target_profile_id);
}

void ProfileDeleteCoordinator::MarkCommitted(
    const std::string& target_profile_id) {
  in_flight_survivors_.erase(target_profile_id);
  if (!target_profile_id.empty()) {
    committed_deleted_.insert(target_profile_id);
  }
}

void ProfileDeleteCoordinator::ClearCommitted(const std::string& profile_id) {
  committed_deleted_.erase(profile_id);
}

bool ProfileDeleteCoordinator::IsDeleting(
    const std::string& profile_id) const {
  return in_flight_survivors_.contains(profile_id);
}

bool ProfileDeleteCoordinator::IsExcluded(
    const std::string& profile_id) const {
  return in_flight_survivors_.contains(profile_id) ||
         committed_deleted_.contains(profile_id);
}

bool ProfileDeleteCoordinator::IsPinnedSurvivor(
    const std::string& profile_id) const {
  for (const auto& [target, survivor] : in_flight_survivors_) {
    if (survivor == profile_id) {
      return true;
    }
  }
  return false;
}

ProfileDeleteCoordinator& GlobalProfileDeleteCoordinator() {
  static auto* instance = new ProfileDeleteCoordinator();
  return *instance;
}

}  // namespace zan
