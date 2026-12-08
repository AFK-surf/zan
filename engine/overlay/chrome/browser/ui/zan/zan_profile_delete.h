#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_DELETE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_DELETE_H_

#include <map>
#include <set>
#include <string>
#include <vector>

namespace zan {

struct ProfileDeleteDecision {
  ProfileDeleteDecision();
  ProfileDeleteDecision(const ProfileDeleteDecision&);
  ProfileDeleteDecision& operator=(const ProfileDeleteDecision&);
  ProfileDeleteDecision(ProfileDeleteDecision&&);
  ProfileDeleteDecision& operator=(ProfileDeleteDecision&&);
  ~ProfileDeleteDecision();

  bool allowed = false;
  std::string error;
  std::string surviving_profile_id;
  bool needs_host_handoff = false;
};

// Pure C++20 process-wide coordinator for safe Profile deletion.
// Prevents concurrent multi-window deletions from:
// 1. deleting the last remaining Profile,
// 2. selecting an in-flight/draining Profile as a host-handoff survivor, or
// 3. concurrently deleting a Profile currently pinned as another deletion's
//    chosen survivor (eliminates out-of-order Space rebinding / handoff races).
class ProfileDeleteCoordinator {
 public:
  ProfileDeleteCoordinator();
  ~ProfileDeleteCoordinator();

  ProfileDeleteDecision TryBeginDelete(
      const std::string& target_profile_id,
      const std::vector<std::string>& all_profile_ids,
      const std::set<std::string>& live_host_profile_ids);

  // Called when deletion is aborted/cancelled (e.g. beforeunload Stay or store
  // error): releases both target and pinned survivor locks cleanly so retries
  // work without leaving stale state.
  void FinishDelete(const std::string& target_profile_id);

  // Called ONLY after Chromium confirms profile removal (OnProfileWillBeRemoved):
  // moves target from in-flight to committed_deleted_ (auto-pruned once absent
  // from ProfileAttributesStorage or explicitly cleared via ClearCommitted on
  // OnProfileWasRemoved/OnProfileAdded) and releases the survivor pin.
  void MarkCommitted(const std::string& target_profile_id);
  // Clears a previously committed tombstone once Chromium finishes removing
  // the profile from ProfileAttributesStorage or creates a fresh profile with
  // the same directory ID.
  void ClearCommitted(const std::string& profile_id);

  bool IsDeleting(const std::string& profile_id) const;
  bool IsExcluded(const std::string& profile_id) const;
  bool IsPinnedSurvivor(const std::string& profile_id) const;

 private:
  std::map<std::string, std::string> in_flight_survivors_;
  std::set<std::string> committed_deleted_;
};

// Process-wide singleton coordinator shared by ZanWindowGroup and
// ZanInvarSidebar (heap-allocated once to avoid exit-time destructors).
ProfileDeleteCoordinator& GlobalProfileDeleteCoordinator();

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PROFILE_DELETE_H_
